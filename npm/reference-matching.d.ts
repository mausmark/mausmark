/** Reference lookup policy, independent of the parser's input dialect. */
export type ReferenceMatching = 'markdown' | 'commonmark';

/** Normalize raw label spelling; no entity/escape decoding or NFC.
 * An empty CommonMark key returns null and must never match a definition.
 */
export function normalizeReferenceLabel(label: string, matching?: ReferenceMatching): string | null;
