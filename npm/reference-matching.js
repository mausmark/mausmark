/** @typedef {'markdown' | 'commonmark'} ReferenceMatching */

// Fold each scalar independently: whole-string lowercasing has contextual sigma
// rules. Upper/lower conversion expands ligatures and sharp s; these exceptions
// preserve dotless i, expand capital sharp s, and keep Cherokee in uppercase.
/** @param {string} char */
function foldCharacter(char) {
  const cp = char.codePointAt(0) ?? 0;
  if (cp === 0x131) return char;
  if (cp === 0x1E9E) return 'ss';
  if ((cp >= 0x13A0 && cp <= 0x13F5) || (cp >= 0x13F8 && cp <= 0x13FD) ||
      (cp >= 0xAB70 && cp <= 0xABBF)) return char.toUpperCase();
  return char.toUpperCase().toLowerCase();
}

/** Normalize raw label spelling. Does not decode entities/escapes or apply NFC.
 * Markdown matches ASCII case only, preserving whitespace. CommonMark trims and
 * collapses ASCII whitespace and folds Unicode using runtime case conversion.
 * Returns null for an empty CommonMark key, which must never match a definition.
 * @param {string} label
 * @param {ReferenceMatching} matching
 * @returns {string | null}
 */
export function normalizeReferenceLabel(label, matching = 'markdown') {
  if (matching === 'markdown') return label.replace(/[A-Z]/g, char => String.fromCharCode(char.charCodeAt(0) + 32));
  if (matching !== 'commonmark') throw new RangeError(`Unknown reference matching policy: ${matching}`);
  const text = label.replace(/[ \t\n\v\f\r]+/g, ' ').replace(/^ | $/g, '');
  if (!text) return null;
  let result = '';
  for (const char of text) result += foldCharacter(char);
  return result;
}
