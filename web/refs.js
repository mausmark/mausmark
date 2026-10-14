import { NodeType } from './abi.js';

// AST references retain their raw fields; first definition wins, including
// definitions inside containers. The DOM consumer owns resolution policy.
export function referenceTable(document) {
  const references = new Map();
  for (let index = 0; index < document.n; index += 1) {
    if (document.type(index) !== NodeType.REF_DEF) continue;
    const { label, url, title, titlePresent = title.length > 0 } = document.link(index);
    const key = label.toLowerCase();
    if (!references.has(key)) references.set(key, { url, title, titlePresent });
  }
  return references;
}
