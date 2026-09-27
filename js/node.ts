import { readFile } from 'node:fs/promises';
import { parserFromInstance } from './core.js';

export {
  ABI_VERSION, Dialect, HtmlMode, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ReferenceStyle,
} from './core.js';
export type { LinkFields, MausmarkDocument, MausmarkParser } from './core.js';

/** Load the package's WASM parser for Node.js. */
export async function createParser(): Promise<import('./core.js').MausmarkParser> {
  const wasm = await readFile(new URL('./mausmark.wasm', import.meta.url));
  const result = await WebAssembly.instantiate(wasm, {});
  return parserFromInstance(result.instance);
}
