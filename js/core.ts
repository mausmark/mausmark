import { ABI_VERSION, Join, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ParseMode, ReferenceStyle } from './abi.js';
export { ABI_VERSION, Dialect, HtmlMode, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ParseMode, ReferenceStyle, TableAlignment } from './abi.js';

const PARSE_MODE_FLAGS = ParseMode.COMMONMARK | ParseMode.NO_TABLE | ParseMode.WIKILINK | ParseMode.MATH;

/** Raw, unresolved LINK/IMAGE/REF_DEF fields. In table cells the table-syntax
 * backslash before an escaped pipe is removed, including in these fields.
 * Absent and empty fields are `''`; a leading TITLE node distinguishes an
 * explicit empty title from no title. */
export interface LinkFields {
  /** Destination as written: other backslash escapes and entities are not processed. */
  readonly url: string;
  /** Title as written, without its quotes. */
  readonly title: string;
  /** Reference label as written; match it against REF_DEF labels yourself. */
  readonly label: string;
  /** How the link was written, and whether `label` needs a definition lookup. */
  readonly style: ReferenceStyle;
}

const PAGE_SIZE = 64 * 1024;
const ALIGNMENT = 16;
const MAX_INPUT_BYTES = 64 * 1024 * 1024;
const MAX_ARENA_BYTES = 512 * 1024 * 1024;
const MAX_WASM_ADDRESS = 0x7fffffff;
const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', {ignoreBOM: true});

function hasBlockRange(type: number): boolean {
  return (type >= NodeType.PARAGRAPH && type <= NodeType.REF_DEF) || type === NodeType.CUSTOM || type === NodeType.MATH_BLOCK ||
    type === NodeType.TABLE || type === NodeType.TABLE_ROW || type === NodeType.TABLE_CELL;
}

type SourceDecoder = (offset: number, length: number) => string;
type SourceDecoderFactory = (source: Uint8Array) => SourceDecoder;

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
  // Start small; parse() doubles the arena until the document fits.
  return Math.min(MAX_ARENA_BYTES, Math.max(PAGE_SIZE, inputLength * 8 + 4096));
}

function isField(type: NodeType): boolean {
  return type === NodeType.URL || type === NodeType.TITLE || type === NodeType.LABEL;
}

/**
 * An immutable JS-owned snapshot of a parsed mausmark AST. Nodes are integer
 * indexes into a preorder table; the root is node `0`.
 */
export interface MausmarkDocument {
  /** Number of nodes; valid indexes are `0` to `nodeCount - 1`. */
  readonly nodeCount: number;
  /** The node's kind. */
  type(index: number): NodeType;
  /**
   * Type-specific value: the heading level on HEADING, the `ReferenceStyle` on
   * LINK and IMAGE, `1` on a WIKILINK embed or display MATH, the `Join` code on
   * TEXT/LITERAL_TEXT, the marker on LIST, or `TableAlignment` on a header TABLE_CELL.
   */
  level(index: number): number;
  /**
   * `ListFlags` bits on LIST and LIST_ITEM. On a FULL or COLLAPSED reference,
   * the number of blanks between its brackets, to restore when the label is
   * undefined. Other bits and nodes are internal.
   */
  flags(index: number): number;
  /** One past the node's last descendant, which is its next sibling's index. */
  subtreeEnd(index: number): number;
  /** UTF-8 byte offset of the node's text slice in the parsed source. */
  offset(index: number): number;
  /** UTF-8 byte length of the node's text slice. */
  length(index: number): number;
  /** Complete syntax for paragraphs, headings, thematic breaks, quotes, lists/items, code, HTML, custom blocks, reference definitions/groups and tables/rows/cells; UTF-8 bytes, end exclusive. */
  blockRange(index: number): {start: number; end: number} | undefined;
  /**
   * The node's own source slice. On BRACE_SPAN and WIKILINK this is the exact
   * raw interior, excluding the brackets and overlapping its parsed children's source ranges.
   * Choose either this raw view or children(); do not concatenate both.
   */
  text(index: number): string;
  /**
   * Direct content children, skipping the leading URL, TITLE and LABEL fields.
   * A WIKILINK written `[[target|]]` has none; show its target instead.
   */
  children(index: number): Iterable<number>;
  /**
   * The node's text chunks joined with their `Join` codes; not recursive.
   * On MATH and MATH_BLOCK this is the untouched source between the dollar signs.
   * Use text() for a BRACE_SPAN's raw interior. Image descriptions with
   * reference containers need renderer-side traversal and resolution instead.
   */
  joinedText(index: number): string;
  /**
   * Raw link fields of a LINK, IMAGE, REF_DEF or WIKILINK; throws for other
   * nodes. A WIKILINK's `url` is its target: a name to resolve, not a URL.
   */
  link(index: number): LinkFields;
}

class PackedDocument implements MausmarkDocument {
  readonly #source: Uint8Array;
  readonly #decodeSource: SourceDecoder | undefined;
  readonly #view: DataView;
  readonly #nodeCount: number;

  constructor(source: Uint8Array, nodes: Uint8Array, nodeCount: number, decodeSource: SourceDecoder | undefined) {
    this.#source = source;
    this.#decodeSource = decodeSource;
    this.#view = new DataView(nodes.buffer, nodes.byteOffset, nodes.byteLength);
    this.#nodeCount = nodeCount;
    this.validateTable();
  }

  get nodeCount(): number {
    return this.#nodeCount;
  }

  type(index: number): NodeType {
    this.checkIndex(index);
    return this.#view.getUint8(index * NODE_SIZE + NodeLayout.TYPE) as NodeType;
  }

  level(index: number): number {
    this.checkIndex(index);
    return this.#view.getUint8(index * NODE_SIZE + NodeLayout.LEVEL);
  }

  flags(index: number): number {
    this.checkIndex(index);
    const bits = this.#view.getInt16(index * NODE_SIZE + NodeLayout.FLAGS, true);
    const type = this.type(index);
    return type === NodeType.HTML_BLOCK ? 0 : type === NodeType.LIST ? bits & 3 : bits;
  }

  subtreeEnd(index: number): number {
    this.checkIndex(index);
    return this.#view.getInt32(index * NODE_SIZE + NodeLayout.SUBTREE_END, true);
  }

  offset(index: number): number {
    this.checkIndex(index);
    const type = this.type(index);
    if (type === NodeType.HTML_BLOCK) {
      const base = index * NODE_SIZE, aux = this.#view.getInt16(base + NodeLayout.FLAGS, true);
      return aux < 0 ? 0 : this.#view.getUint32(base + NodeLayout.OFFSET, true) + aux;
    }
    if (hasBlockRange(type) && (type !== NodeType.LIST || !this.length(index))) return 0;
    return this.#view.getUint32(index * NODE_SIZE + NodeLayout.OFFSET, true);
  }

  length(index: number): number {
    this.checkIndex(index);
    const type = this.type(index);
    if (type === NodeType.LIST) return this.#view.getUint16(index * NODE_SIZE + NodeLayout.FLAGS, true) >>> 2;
    if (type === NodeType.HTML_BLOCK) {
      const base = index * NODE_SIZE, aux = this.#view.getInt16(base + NodeLayout.FLAGS, true);
      return aux < 0 ? 0 : this.#view.getUint32(base + NodeLayout.BLOCK_END, true) -
        this.#view.getUint32(base + NodeLayout.OFFSET, true) - aux;
    }
    if (hasBlockRange(type)) return 0;
    return this.#view.getUint32(index * NODE_SIZE + NodeLayout.LENGTH, true);
  }

  blockRange(index: number): {start: number; end: number} | undefined {
    const type = this.type(index);
    if (!hasBlockRange(type)) return undefined;
    const base = index * NODE_SIZE;
    return {start: this.#view.getUint32(base + NodeLayout.OFFSET, true),
      end: this.#view.getUint32(base + NodeLayout.BLOCK_END, true)};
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
      if (this.type(child) === NodeType.TEXT || this.type(child) === NodeType.LITERAL_TEXT) {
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
    if (type !== NodeType.LINK && type !== NodeType.IMAGE && type !== NodeType.REF_DEF && type !== NodeType.WIKILINK) {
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
    return { url, title, label, style: type === NodeType.WIKILINK ? ReferenceStyle.INLINE : this.level(index) as ReferenceStyle };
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
    // Decode the owned bytes: slicing a cached source string can keep that
    // entire string (or its larger parent) alive through a small text result.
    if (this.#decodeSource !== undefined) return this.#decodeSource(offset, length);
    return decoder.decode(this.#source.subarray(offset, offset + length));
  }

  private validateTable(): void {
    const count = this.#nodeCount;
    const view = this.#view;
    const sourceLength = this.#source.byteLength;
    if (!Number.isInteger(count) || count < 0 || view.byteLength !== count * NODE_SIZE) {
      throw new Error('mausmark: malformed AST node table');
    }
    for (let index = 0; index < count; index += 1) {
      const base = index * NODE_SIZE;
      const type = view.getUint8(base + NodeLayout.TYPE);
      const end = view.getInt32(base + NodeLayout.SUBTREE_END, true);
      if (type < NodeType.DOC || type > NODE_TYPE_MAX || end <= index || end > count) {
        throw new Error(`mausmark: malformed AST node ${index}`);
      }
      const offset = view.getUint32(base + NodeLayout.OFFSET, true);
      if (hasBlockRange(type)) {
        const blockEnd = view.getUint32(base + NodeLayout.BLOCK_END, true);
        if (blockEnd > sourceLength || offset > blockEnd || (offset === blockEnd && type !== NodeType.TABLE_CELL)) {
          throw new Error(`mausmark: malformed block range on node ${index}`);
        }
        if (type === NodeType.HTML_BLOCK) {
          const aux = view.getInt16(base + NodeLayout.FLAGS, true);
          // A leaf's payload skips aux (0-3) indent bytes and ends with the block.
          const valid = end === index + 1 ? aux >= 0 && aux <= 3 && offset + aux < blockEnd : aux === -1;
          if (!valid) throw new Error(`mausmark: malformed HTML payload on node ${index}`);
        } else if (type === NodeType.LIST) {
          const digits = view.getUint16(base + NodeLayout.FLAGS, true) >>> 2;
          if (digits > 9 || digits > blockEnd - offset) throw new Error(`mausmark: malformed block range on node ${index}`);
        }
        continue;
      }
      const length = view.getUint32(base + NodeLayout.LENGTH, true);
      if (offset > sourceLength || length > sourceLength - offset) {
        throw new Error(`mausmark: malformed text range on node ${index}`);
      }
    }
  }
}

/** A synchronously usable parser after its WASM module has initialized. */
export interface MausmarkParser {
  /** Parse `markdown` with combinable ParseMode flags (default: Markdown). */
  parse(markdown: string, mode?: ParseMode): MausmarkDocument;
}

class WasmParser implements MausmarkParser {
  readonly #wasm: MausmarkWasm;
  readonly #createSourceDecoder: SourceDecoderFactory | undefined;

  constructor(wasm: MausmarkWasm, createDecoder: SourceDecoderFactory | undefined) {
    this.#wasm = wasm;
    this.#createSourceDecoder = createDecoder;
  }

  parse(markdown: string, mode: ParseMode = ParseMode.MARKDOWN): MausmarkDocument {
    if (typeof markdown !== 'string') throw new TypeError('mausmark: markdown must be a string');
    // A typo such as 'cm' must not silently parse as Markdown.
    if (!Number.isInteger(mode) || (mode & ~PARSE_MODE_FLAGS) !== 0) {
      throw new TypeError('mausmark: mode must be a combination of ParseMode flags');
    }
    const source = encoder.encode(markdown);
    if (source.byteLength > MAX_INPUT_BYTES) {
      throw new RangeError(`mausmark: input exceeds the ${MAX_INPUT_BYTES / 1024 / 1024} MiB limit`);
    }

    const inputPointer = align(this.#wasm.heapBase);
    const arenaPointer = align(checkedAdd(inputPointer, source.byteLength, 'input address exceeds the WASM address limit'));
    let arenaSize = initialArenaSize(source.byteLength);

    this.ensureMemory(checkedAdd(arenaPointer, arenaSize, 'input and arena exceed the WASM address limit'));
    new Uint8Array(this.#wasm.memory.buffer, inputPointer, source.byteLength).set(source);
    while (true) {
      const headerPointer = this.#wasm.parseDom(inputPointer, source.byteLength, arenaPointer, arenaSize, mode);
      if (headerPointer >= 0) return this.copyDocument(source, headerPointer);
      if (arenaSize >= MAX_ARENA_BYTES) {
        throw new RangeError(`mausmark: parsing requires more than the ${MAX_ARENA_BYTES / 1024 / 1024} MiB arena limit`);
      }
      arenaSize = Math.min(MAX_ARENA_BYTES, arenaSize * 2);
      this.ensureMemory(checkedAdd(arenaPointer, arenaSize, 'input and arena exceed the WASM address limit'));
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
    return new PackedDocument(source, new Uint8Array(memory, nodesPointer, nodeBytes).slice(), nodeCount,
      this.#createSourceDecoder?.(source));
  }
}

/** @internal Shared loader validation used by the Node and browser entry points. */
export function parserFromInstance(instance: WebAssembly.Instance, createDecoder?: SourceDecoderFactory): MausmarkParser {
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
  if (abiVersion() !== ABI_VERSION) throw new Error('mausmark: unsupported WASM ABI version');
  return new WasmParser({
    memory,
    heapBase: heapBase.value,
    parseDom: parseDom as MausmarkWasm['parseDom'],
  }, createDecoder);
}
