import { parserFromInstance } from './core.js';

export {
  ABI_VERSION, Dialect, HtmlMode, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ParseMode, ReferenceStyle, TableAlignment,
} from './core.js';
export type { LinkFields, MausmarkDocument, MausmarkParser } from './core.js';

/** Fetch and initialize the package-relative WASM parser in a browser. */
export async function createParser(): Promise<import('./core.js').MausmarkParser> {
  const response = await fetch(new URL('./mausmark.wasm', import.meta.url));
  if (!response.ok) throw new Error(`mausmark: failed to fetch WASM (${response.status} ${response.statusText})`);

  let instance: WebAssembly.Instance;
  try {
    instance = (await WebAssembly.instantiateStreaming(response.clone(), {})).instance;
  } catch {
    instance = (await WebAssembly.instantiate(await response.arrayBuffer(), {})).instance;
  }
  return parserFromInstance(instance);
}
