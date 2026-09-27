/** The flat AST node kinds produced by mausmark. */
export const NodeType = Object.freeze({
  DOC: 0, PARAGRAPH: 1, HEADER: 2, BLOCKQUOTE: 3, LIST: 4, LIST_ITEM: 5,
  CODE_BLOCK: 6, HR: 7, TEXT: 8, EMPH: 9, STRONG: 10, CODE_SPAN: 11,
  LINK: 12, IMAGE: 13, HTML_SPAN: 14, LINE_BREAK: 15, SPAN: 16, CUSTOM: 17,
  REF_DEFS: 18, REF_DEF: 19, URL: 20, TITLE: 21, LABEL: 22,
  // Appended, not inserted: these are the C wire values, so a new kind goes on
  // the end even though this one is a block. See NodeType in src/parser.h.
  HTML_BLOCK: 23,
  TEXT_RAW: 24, // escaped '&' in CommonMark: do not entity-decode with adjacent text
} as const);

/** Highest NodeType value, for bounds-checking a node's kind. */
export const NODE_TYPE_MAX = NodeType.TEXT_RAW;
export type NodeType = (typeof NodeType)[keyof typeof NodeType];

/** Raw reference syntax carried by LINK and IMAGE node levels. */
export const ReferenceStyle = Object.freeze({
  INLINE: 0, FULL: 1, COLLAPSED: 2, SHORTCUT: 3, AUTOLINK_EMAIL: 4, AUTOLINK_URI: 5,
} as const);
export type ReferenceStyle = (typeof ReferenceStyle)[keyof typeof ReferenceStyle];

/** Prefix emitted before a TEXT chunk while joining chunk children. */
export const Join = Object.freeze({ NONE: 0, SPACE: 1, NL: 2 } as const);
export type Join = (typeof Join)[keyof typeof Join];

export const ListFlags = Object.freeze({ ORDERED: 1, LOOSE: 2 } as const);
export type ListFlags = (typeof ListFlags)[keyof typeof ListFlags];

export interface LinkFields {
  readonly url: string;
  readonly title: string;
  readonly label: string;
  readonly style: ReferenceStyle;
}

const PAGE_SIZE = 64 * 1024;
const ALIGNMENT = 16;
const NODE_SIZE = 16;
const MAX_INPUT_BYTES = 64 * 1024 * 1024;
const MAX_ARENA_BYTES = 512 * 1024 * 1024;
const MAX_WASM_ADDRESS = 0x7fffffff;
const decoder = new TextDecoder();

interface MausmarkWasm {
  readonly memory: WebAssembly.Memory;
  readonly heapBase: number;
  readonly parseDom: (input: number, inputLength: number, arena: number, arenaSize: number, dialect: number) => number;
}

function align(value: number): number {
  if (!Number.isSafeInteger(value) || value < 0 || value > MAX_WASM_ADDRESS - (ALIGNMENT - 1)) {
    throw new Error('mausmark: invalid WASM heap base');
  }
  return (value + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
}

function checkedAdd(left: number, right: number, message: string): number {
  if (!Number.isSafeInteger(left) || !Number.isSafeInteger(right) || left < 0 || right < 0 || left > MAX_WASM_ADDRESS - right) {
    throw new RangeError(`mausmark: ${message}`);
  }
  return left + right;
}

function initialArenaSize(inputLength: number): number {
  // Most documents need far less than the old fixed 64 MiB arena.
  return Math.min(MAX_ARENA_BYTES, Math.max(PAGE_SIZE, inputLength * 8 + 4096));
}

function isField(type: NodeType): boolean {
  return type === NodeType.URL || type === NodeType.TITLE || type === NodeType.LABEL;
}

/** An immutable JS-owned snapshot of a parsed mausmark AST. */
export interface MausmarkDocument {
  readonly nodeCount: number;
  type(index: number): NodeType;
  level(index: number): number;
  flags(index: number): number;
  subtreeEnd(index: number): number;
  offset(index: number): number;
  length(index: number): number;
  text(index: number): string;
  children(index: number): Iterable<number>;
  joinedText(index: number): string;
  link(index: number): LinkFields;
}

class PackedDocument implements MausmarkDocument {
  readonly #source: Uint8Array;
  readonly #nodes: Uint8Array;
  readonly #view: DataView;
  readonly #nodeCount: number;

  constructor(source: Uint8Array, nodes: Uint8Array, nodeCount: number) {
    this.#source = source;
    this.#nodes = nodes;
    this.#view = new DataView(nodes.buffer, nodes.byteOffset, nodes.byteLength);
    this.#nodeCount = nodeCount;
    this.validateTable();
  }

  get nodeCount(): number {
    return this.#nodeCount;
  }

  type(index: number): NodeType {
    this.checkIndex(index);
    return this.#view.getUint8(index * NODE_SIZE) as NodeType;
  }

  level(index: number): number {
    this.checkIndex(index);
    return this.#view.getUint8(index * NODE_SIZE + 1);
  }

  flags(index: number): number {
    this.checkIndex(index);
    return this.#view.getInt16(index * NODE_SIZE + 2, true);
  }

  subtreeEnd(index: number): number {
    this.checkIndex(index);
    return this.#view.getInt32(index * NODE_SIZE + 4, true);
  }

  offset(index: number): number {
    this.checkIndex(index);
    return this.#view.getUint32(index * NODE_SIZE + 8, true);
  }

  length(index: number): number {
    this.checkIndex(index);
    return this.#view.getUint16(index * NODE_SIZE + 12, true);
  }

  text(index: number): string {
    this.checkIndex(index);
    const offset = this.offset(index);
    return this.decode(offset, this.length(index));
  }

  *children(index: number): Iterable<number> {
    this.checkIndex(index);
    const end = this.subtreeEnd(index);
    let child = index + 1;
    while (child < end && isField(this.type(child))) child = this.subtreeEnd(child);
    while (child < end) {
      yield child;
      child = this.subtreeEnd(child);
    }
  }

  joinedText(index: number): string {
    this.checkIndex(index);
    let foundChild = false;
    let result = '';
    for (const child of this.children(index)) {
      foundChild = true;
      if (this.type(child) === NodeType.TEXT) {
        const join = this.level(child);
        if (join === Join.SPACE) result += ' ';
        else if (join === Join.NL) result += '\n';
      }
      result += this.text(child);
    }
    return foundChild ? result : this.text(index);
  }

  link(index: number): LinkFields {
    this.checkIndex(index);
    const type = this.type(index);
    if (type !== NodeType.LINK && type !== NodeType.IMAGE && type !== NodeType.REF_DEF) {
      throw new TypeError(`mausmark: node ${index} is not a link, image, or reference definition`);
    }

    let url = '';
    let title = '';
    let label = '';
    const end = this.subtreeEnd(index);
    for (let child = index + 1; child < end && isField(this.type(child)); child = this.subtreeEnd(child)) {
      if (this.type(child) === NodeType.URL) url = this.joinedText(child);
      else if (this.type(child) === NodeType.TITLE) title = this.joinedText(child);
      else label = this.joinedText(child);
    }
    return { url, title, label, style: this.level(index) as ReferenceStyle };
  }

  private checkIndex(index: number): void {
    if (!Number.isInteger(index) || index < 0 || index >= this.nodeCount) {
      throw new RangeError(`mausmark: node index ${String(index)} is out of bounds`);
    }
  }

  private decode(offset: number, length: number): string {
    if (offset > this.#source.byteLength || length > this.#source.byteLength - offset) {
      throw new Error('mausmark: malformed AST text range');
    }
    return decoder.decode(this.#source.subarray(offset, offset + length));
  }

  private validateTable(): void {
    if (!Number.isInteger(this.nodeCount) || this.nodeCount < 0 || this.#nodes.byteLength !== this.nodeCount * NODE_SIZE) {
      throw new Error('mausmark: malformed AST node table');
    }
    for (let index = 0; index < this.nodeCount; index += 1) {
      const type = this.type(index);
      const end = this.subtreeEnd(index);
      if (type < NodeType.DOC || type > NODE_TYPE_MAX || end <= index || end > this.nodeCount) {
        throw new Error(`mausmark: malformed AST node ${index}`);
      }
      const offset = this.offset(index);
      const length = this.length(index);
      if (offset > this.#source.byteLength || length > this.#source.byteLength - offset) {
        throw new Error(`mausmark: malformed text range on node ${index}`);
      }
    }
  }
}

/**
 * Which of the two input languages the source is written in. They are peers:
 * MARKDOWN is original Markdown (4-space indented code, no fences), COMMONMARK
 * is CommonMark 0.31.2 (fenced code, info strings). mausmark's own `{...}`
 * custom spans and blocks exist in both.
 */
export const Dialect = { MARKDOWN: 0, COMMONMARK: 1 } as const;
export type Dialect = (typeof Dialect)[keyof typeof Dialect];

/** A synchronously usable parser after its WASM module has initialized. */
export interface MausmarkParser {
  parse(markdown: string, dialect?: Dialect): MausmarkDocument;
}

class WasmParser implements MausmarkParser {
  readonly #wasm: MausmarkWasm;

  constructor(wasm: MausmarkWasm) {
    this.#wasm = wasm;
  }

  parse(markdown: string, dialect: Dialect = Dialect.MARKDOWN): MausmarkDocument {
    if (typeof markdown !== 'string') throw new TypeError('mausmark: markdown must be a string');
    const source = new TextEncoder().encode(markdown);
    if (source.byteLength > MAX_INPUT_BYTES) {
      throw new RangeError(`mausmark: input exceeds the ${MAX_INPUT_BYTES / 1024 / 1024} MiB limit`);
    }

    const inputPointer = align(this.#wasm.heapBase);
    const arenaPointer = align(checkedAdd(inputPointer, source.byteLength, 'input address exceeds the WASM address limit'));
    let arenaSize = initialArenaSize(source.byteLength);

    while (true) {
      const required = checkedAdd(arenaPointer, arenaSize, 'input and arena exceed the WASM address limit');
      this.ensureMemory(required);
      new Uint8Array(this.#wasm.memory.buffer, inputPointer, source.byteLength).set(source);
      const headerPointer = this.#wasm.parseDom(inputPointer, source.byteLength, arenaPointer, arenaSize, dialect);
      if (headerPointer >= 0) return this.copyDocument(source, headerPointer);
      if (arenaSize >= MAX_ARENA_BYTES) {
        throw new RangeError(`mausmark: parsing requires more than the ${MAX_ARENA_BYTES / 1024 / 1024} MiB arena limit`);
      }
      arenaSize = Math.min(MAX_ARENA_BYTES, arenaSize * 2);
    }
  }

  private ensureMemory(required: number): void {
    const available = this.#wasm.memory.buffer.byteLength;
    if (required <= available) return;
    try {
      this.#wasm.memory.grow(Math.ceil((required - available) / PAGE_SIZE));
    } catch (error) {
      throw new RangeError(`mausmark: unable to grow WASM memory for parse: ${error instanceof Error ? error.message : String(error)}`);
    }
  }

  private copyDocument(source: Uint8Array, headerPointer: number): MausmarkDocument {
    const memory = this.#wasm.memory.buffer;
    if (!Number.isInteger(headerPointer) || headerPointer < 0 || headerPointer > memory.byteLength - 8) {
      throw new Error('mausmark: malformed AST header pointer');
    }
    const header = new DataView(memory, headerPointer, 8);
    const nodesPointer = header.getInt32(0, true);
    const nodeCount = header.getInt32(4, true);
    if (nodesPointer < 0 || nodeCount < 0 || nodeCount > Math.floor((memory.byteLength - nodesPointer) / NODE_SIZE)) {
      throw new Error('mausmark: malformed AST header');
    }
    const nodeBytes = nodeCount * NODE_SIZE;
    return new PackedDocument(source, new Uint8Array(memory, nodesPointer, nodeBytes).slice(), nodeCount);
  }
}

/** @internal Shared loader validation used by the Node and browser entry points. */
export function parserFromInstance(instance: WebAssembly.Instance): MausmarkParser {
  const exports = instance.exports as Record<string, unknown>;
  const memory = exports.memory;
  const heapBase = exports.__heap_base;
  const abiVersion = exports.mm_abi_version;
  const parseDom = exports.mm_parse_dom;
  if (!(memory instanceof WebAssembly.Memory) || !(heapBase instanceof WebAssembly.Global) ||
      typeof abiVersion !== 'function' || typeof parseDom !== 'function') {
    throw new Error('mausmark: WASM module is missing required ABI exports');
  }
  if (typeof heapBase.value !== 'number' || !Number.isInteger(heapBase.value) || heapBase.value < 0) {
    throw new Error('mausmark: WASM __heap_base is invalid');
  }
  if (abiVersion() !== 3) throw new Error('mausmark: unsupported WASM ABI version');
  return new WasmParser({
    memory,
    heapBase: heapBase.value,
    parseDom: parseDom as MausmarkWasm['parseDom'],
  });
}
