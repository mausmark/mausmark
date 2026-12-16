// HTML equivalence for the own-renderer headline. Each parser serializes with
// its own conventions (a newline after <li>, `&#39;` or `'`, `"` or `&quot;`,
// `<br>` or `<br />`), so byte equality with the CommonMark expected output
// would rank serializers, not parsers. This follows the approach of the
// CommonMark spec's own test normalizer (test/normalize.py):
//
//   - character references in text and attribute values are decoded and
//     re-escaped one canonical way (&amp; &lt; &gt; &quot;);
//   - tag names are lowercased, attributes sorted, `<x />` written as `<x>`;
//   - outside <pre>, whitespace runs collapse to one space, and whitespace
//     next to a block-level tag is dropped;
//   - heading `id` attributes are ignored: Ox Content always generates them.
//
// URLs are compared as written, so a destination encoded differently (`\` vs
// `%5C`) remains a difference. Exact byte equality is reported alongside.

const BLOCK = new Set(["article", "header", "aside", "hgroup", "blockquote", "hr", "iframe", "body", "li", "map", "button",
  "object", "canvas", "ol", "caption", "output", "col", "p", "colgroup", "pre", "dd", "progress", "div", "section", "dl",
  "table", "td", "dt", "tbody", "embed", "textarea", "fieldset", "tfoot", "figcaption", "th", "figure", "thead", "footer",
  "tr", "form", "ul", "h1", "h2", "h3", "h4", "h5", "h6", "video", "script", "style"]);
const HEADING = /^h[1-6]$/;
const NAMED = { amp: "&", lt: "<", gt: ">", quot: "\"", apos: "'" };

// Only references whose spelling varies between renderers are decoded; any
// other named reference passes through unchanged on both sides.
function decode(text) {
  return text.replace(/&(#[xX][0-9a-fA-F]{1,6}|#[0-9]{1,7}|amp|lt|gt|quot|apos);/g, (whole, name) => {
    if (name[0] !== "#") return NAMED[name];
    const code = name[1] === "x" || name[1] === "X" ? parseInt(name.slice(2), 16) : parseInt(name.slice(1), 10);
    return code > 0 && code <= 0x10ffff ? String.fromCodePoint(code) : whole;
  });
}

function escape(text) {
  return text.replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", "\"": "&quot;" })[c]);
}

// One markup token starting at `at` (which holds '<'), or null when the '<' does
// not begin markup. Quoted attribute values may contain '>'.
function markupEnd(html, at) {
  if (html.startsWith("<!--", at)) { const end = html.indexOf("-->", at + 4); return end < 0 ? html.length : end + 3; }
  if (html.startsWith("<![CDATA[", at)) { const end = html.indexOf("]]>", at); return end < 0 ? html.length : end + 3; }
  if (html.startsWith("<?", at)) { const end = html.indexOf("?>", at); return end < 0 ? html.length : end + 2; }
  if (!/^<[!/]?[A-Za-z]/.test(html.slice(at, at + 3))) return -1;
  let quote = null;
  for (let i = at + 1; i < html.length; i++) {
    const c = html[i];
    if (quote) { if (c === quote) quote = null; }
    else if (c === "\"" || c === "'") quote = c;
    else if (c === ">") return i + 1;
  }
  return -1;
}

function tag(raw) {
  if (/^<(!|\?)/.test(raw)) return { raw, name: null };
  const closing = raw[1] === "/";
  const body = raw.slice(closing ? 2 : 1, raw.length - 1).replace(/\/\s*$/, "");
  const name = /^[A-Za-z][A-Za-z0-9-]*/.exec(body)[0].toLowerCase();
  if (closing) return { raw: `</${name}>`, name, closing };
  const attributes = [];
  const pattern = /([^\s"'=<>`/]+)(?:\s*=\s*("[^"]*"|'[^']*'|[^\s"'=<>`]+))?/g;
  let match;
  const rest = body.slice(name.length);
  while ((match = pattern.exec(rest))) {
    const key = match[1].toLowerCase();
    if (HEADING.test(name) && key === "id") continue;
    const value = match[2] === undefined ? null : decode(match[2].replace(/^["']|["']$/g, ""));
    attributes.push(value === null ? key : `${key}="${escape(value)}"`);
  }
  attributes.sort();
  return { raw: `<${[name, ...attributes].join(" ")}>`, name, closing: false };
}

export function normalizeHtml(html) {
  let output = "", inPre = false, last = null;
  const text = (data) => {
    let value = decode(data);
    if (last?.name === "br") value = value.replace(/^\n+/, "");
    if (!inPre) {
      value = value.replace(/\s+/g, " ");
      if (last && BLOCK.has(last.name)) value = last.closing ? value.trim() : value.replace(/^\s+/, "");
    }
    output += escape(value);
  };
  let at = 0;
  while (at < html.length) {
    const open = html.indexOf("<", at);
    let end = open < 0 ? -1 : markupEnd(html, open);
    // A '<' that starts no markup is text.
    let next = open;
    while (next >= 0 && end < 0) { next = html.indexOf("<", next + 1); end = next < 0 ? -1 : markupEnd(html, next); }
    if (next < 0) { text(html.slice(at)); last = null; break; }
    if (next > at) { text(html.slice(at, next)); last = null; }
    const token = tag(html.slice(next, end));
    if (token.name && BLOCK.has(token.name) && !inPre) output = output.replace(/\s+$/, "");
    if (token.name === "pre") inPre = !token.closing;
    output += token.raw;
    last = token;
    at = end;
  }
  return output.trim();
}
