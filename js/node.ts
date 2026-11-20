import { readFile } from 'node:fs/promises';
import { Buffer } from 'node:buffer';
import { parserFromInstance } from './core.js';

export {
  ABI_VERSION, Dialect, HtmlMode, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ParseMode, ReferenceStyle, TableAlignment,
} from './core.js';
export type { LinkFields, MausmarkDocument, MausmarkParser } from './core.js';

function createSourceDecoder(source: Uint8Array): (offset: number, length: number) => string {
  // Share the document's owned bytes, not WASM memory or the input string.
  const buffer = Buffer.from(source.buffer, source.byteOffset, source.byteLength);
  return (offset, length) => {
    const end = offset + length;
    return buffer.toString('utf8', offset, end);
  };
}

/** Load the package's WASM parser for Node.js. */
export async function createParser(): Promise<import('./core.js').MausmarkParser> {
  const wasm = await readFile(new URL('./mausmark.wasm', import.meta.url));
  const result = await WebAssembly.instantiate(wasm, {});
  return parserFromInstance(result.instance, createSourceDecoder);
}
