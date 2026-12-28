import { NodeType } from './abi.js';
import { normalizeReferenceLabel } from '../npm/reference-matching.js';

// AST references retain their raw fields; first definition wins, including
// definitions inside containers. The DOM consumer owns resolution policy.
export function referenceTable(document, matching = 'markdown') {
  normalizeReferenceLabel('', matching);
  const references = new Map();
  for (let index = 0; index < document.n; index += 1) {
    if (document.type(index) !== NodeType.REF_DEF) continue;
    const { label, url, title, titlePresent = title.length > 0 } = document.link(index);
    const key = normalizeReferenceLabel(label, matching);
    if (key === null) continue;
    if (!references.has(key)) references.set(key, { url, title, titlePresent });
  }
  return references;
}
