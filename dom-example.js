// A small Markdown-to-DOM renderer over a mausmark document. Copy it and adapt it.
//
//     import {createParser} from "mausmark"
//     import {renderToDom} from "./dom-example.js"
//
//     const parser = await createParser()
//     renderToDom(parser.parse(markdown), document.querySelector("article"))
//
// Text goes in through text nodes and attributes through setAttribute, so
// nothing here escapes HTML by hand. That removes escaping, not policy: with
// untrusted input you still decide which URL schemes to allow (`javascript:`
// passes through as written) and what to do with raw HTML (shown as text here).

import {Join, ListFlags, NodeType, ReferenceStyle} from "mausmark";
import {normalizeReferenceLabel} from "mausmark/references";

/** @import {MausmarkDocument} from "mausmark" */
/** @import {ReferenceMatching} from "mausmark/references" */

/**
 * Append the rendered document to `parent`.
 * @param {MausmarkDocument} doc
 * @param {ParentNode} parent
 * @param {{referenceMatching?: ReferenceMatching}} options Renderer lookup policy,
 * independent of the input dialect. Defaults to original Markdown matching.
 */
export function renderToDom(doc, parent, {referenceMatching = "markdown"} = {}) {
    normalizeReferenceLabel("", referenceMatching); // validate even a reference-free document
    const definitions = collectDefinitions(doc, referenceMatching);

    /** @param {number} index @param {ParentNode} into */
    function children(index, into) {
        let run = "", end = -1;
        function flush() {
            if (run) into.append(decodeEntities(run));
            run = "";
        }
        for (const child of doc.children(index)) {
            if (doc.type(child) === NodeType.TEXT) {
                const join = doc.level(child);
                if (join !== Join.NONE || doc.offset(child) !== end) flush();
                run += joinPrefix(join) + doc.text(child);
                end = doc.offset(child) + doc.length(child);
            } else {
                flush();
                end = -1;
                render(child, into);
            }
        }
        flush();
    }

    /** @param {string} tag @param {number} index @param {ParentNode} into */
    function element(tag, index, into) {
        const el = document.createElement(tag);
        children(index, el);
        into.append(el);
        return el;
    }

    // An undefined reference is not a link: put its brackets back as text.
    /** @param {number} index @param {ParentNode} into */
    function literalReference(index, into) {
        const {label, style} = doc.link(index);
        if (doc.type(index) === NodeType.IMAGE) {
            into.append("![" + altText(doc, index, definitions, referenceMatching));
        } else {
            into.append("[");
            children(index, into);
        }
        into.append("]");
        if (style === ReferenceStyle.FULL) {
            into.append("[" + unescapeLink(label) + "]");
        } else if (style === ReferenceStyle.COLLAPSED) {
            into.append("[]");
        }
    }

    /** @param {number} index @param {ParentNode} into */
    function render(index, into) {
        switch (doc.type(index)) {
        case NodeType.DOC:
        case NodeType.SPAN:
            children(index, into);
            return;
        case NodeType.BRACE_SPAN:
            // Remove these two append calls to omit delimiters. Alternatively,
            // interpret doc.text(index) yourself and skip children entirely.
            into.append("{");
            children(index, into);
            into.append("}");
            return;
        case NodeType.PARAGRAPH:
            element("p", index, into);
            return;
        case NodeType.HEADING:
            element("h" + doc.level(index), index, into);
            return;
        case NodeType.BLOCKQUOTE:
            element("blockquote", index, into);
            return;
        case NodeType.LIST: {
            const list = element(doc.flags(index) & ListFlags.ORDERED ? "ol" : "ul", index, into);
            // The start number's digits; empty in the Markdown dialect, where it has no meaning.
            const start = doc.text(index);
            if (start !== "" && Number(start) !== 1) {
                list.setAttribute("start", String(Number(start)));
            }
            return;
        }
        case NodeType.LIST_ITEM: {
            const item = document.createElement("li");
            const loose = doc.flags(index) & ListFlags.LOOSE;
            for (const child of doc.children(index)) {
                // A tight item's paragraphs render without <p> wrappers.
                if (!loose && doc.type(child) === NodeType.PARAGRAPH) {
                    children(child, item);
                } else {
                    render(child, item);
                }
            }
            into.append(item);
            return;
        }
        case NodeType.CODE_BLOCK: {
            const code = document.createElement("code");
            // A fenced block's info string is its leading LABEL field, which
            // children() and joinedText() skip.
            const hasInfo = index + 1 < doc.subtreeEnd(index) && doc.type(index + 1) === NodeType.LABEL;
            const language = hasInfo ? decodeEntities(doc.joinedText(index + 1)).trim().split(/\s+/)[0] : "";
            if (language) {
                code.className = "language-" + language;
            }
            code.append(doc.joinedText(index));
            const pre = document.createElement("pre");
            pre.append(code);
            into.append(pre);
            return;
        }
        case NodeType.THEMATIC_BREAK:
            into.append(document.createElement("hr"));
            return;
        case NodeType.EMPH:
            element("em", index, into);
            return;
        case NodeType.STRONG:
            element("strong", index, into);
            return;
        case NodeType.CODE_SPAN: {
            const code = document.createElement("code");
            code.append(doc.joinedText(index));
            into.append(code);
            return;
        }
        case NodeType.LINK: {
            const target = resolve(doc, index, definitions, referenceMatching);
            if (!target) {
                literalReference(index, into);
                return;
            }
            const a = document.createElement("a");
            a.setAttribute("href", target.url);
            if (target.titlePresent) {
                a.setAttribute("title", target.title);
            }
            children(index, a);
            into.append(a);
            return;
        }
        case NodeType.IMAGE: {
            const target = resolve(doc, index, definitions, referenceMatching);
            if (!target) {
                literalReference(index, into);
                return;
            }
            const img = document.createElement("img");
            img.setAttribute("src", target.url);
            img.setAttribute("alt", altText(doc, index, definitions, referenceMatching));
            if (target.titlePresent) {
                img.setAttribute("title", target.title);
            }
            into.append(img);
            return;
        }
        case NodeType.HTML_BLOCK:
        case NodeType.HTML_INLINE:
            // Raw HTML stays inert text. To render trusted HTML instead, parse
            // joinedText() with a <template> element, after sanitizing it.
            into.append(doc.joinedText(index));
            return;
        case NodeType.CUSTOM:
            // A raw multiline custom block: yours to interpret.
            into.append(doc.joinedText(index));
            return;
        case NodeType.TEXT:
            into.append(joinPrefix(doc.level(index)) + decodeEntities(doc.text(index)));
            return;
        case NodeType.LITERAL_TEXT:
            into.append(doc.text(index)); // must not be entity-decoded
            return;
        case NodeType.HARD_BREAK:
            into.append(document.createElement("br"));
            return;
        // REF_DEFS and REF_DEF produce no output.
        }
    }

    render(0, parent);
}

// A text chunk's join code is what comes before it: Join.NL is a soft line break.
/** @param {number} join */
function joinPrefix(join) {
    return join === Join.NL ? "\n" : join === Join.SPACE ? " " : "";
}

// Only complete Markdown references are eligible. Attribute-context decoding
// plus the partial-match guard below keeps unknown names such as &notit; intact.
// The token grammar cannot inject attribute delimiters.
const entityPattern = /&(?:#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[A-Za-z][A-Za-z0-9]{1,31});/g;
/** @param {string} token */
function decodeEntity(token) {
    if (token[1] === "#") {
        // CommonMark keeps valid control scalars, unlike HTML's legacy numeric
        // reference remapping (for example, &#128; is U+0080, not the euro sign).
        const hex = token[2] === "x" || token[2] === "X";
        const value = parseInt(token.slice(hex ? 3 : 2, -1), hex ? 16 : 10);
        return value === 0 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)
            ? "\ufffd" : String.fromCodePoint(value);
    }
    const span = document.createElement("span");
    span.innerHTML = '<span data-entity="' + token + '"></span>';
    const decoded = span.firstElementChild?.getAttribute("data-entity") ?? token;
    // Some engines still consume a legacy prefix in attribute context. A
    // leftover semicolon identifies that partial match: no complete HTML named
    // reference expands to multiple characters ending in ';' (&semi; is ';').
    return decoded.length > 1 && decoded.endsWith(";") ? token : decoded;
}

/** @param {string} text */
function decodeEntities(text) {
    return text.replace(entityPattern, decodeEntity);
}

// An image description is alt text held as chunks: the literal source in
// Markdown, the text between the markup in CommonMark. Chunks follow the text
// rule above: TEXT decodes entities, LITERAL_TEXT (an escaped `&`, code, inline
// HTML) does not. Reference nodes remain until the renderer resolves them.
/**
 * @param {MausmarkDocument} doc
 * @param {number} index
 * @param {Map<string, {url: string, title: string, titlePresent: boolean}>} definitions
 * @param {ReferenceMatching} matching
 * @returns {string}
 */
function altText(doc, index, definitions, matching) {
    let text = "", run = "", end = -1;
    function flush() { text += decodeEntities(run); run = ""; }
    for (const child of doc.children(index)) {
        const type = doc.type(child);
        if (type === NodeType.TEXT) {
            if (doc.level(child) !== Join.NONE || doc.offset(child) !== end) flush();
            run += joinPrefix(doc.level(child)) + doc.text(child);
            end = doc.offset(child) + doc.length(child);
        } else {
            flush(); end = -1;
            if (type === NodeType.LINK || type === NodeType.IMAGE) {
                const content = altText(doc, child, definitions, matching);
                if (resolve(doc, child, definitions, matching)) text += content;
                else {
                    const {label, style} = doc.link(child);
                    text += (type === NodeType.IMAGE ? "![" : "[") + content + "]";
                    if (style === ReferenceStyle.FULL) text += "[" + unescapeLink(label) + "]";
                    else if (style === ReferenceStyle.COLLAPSED) text += "[]";
                }
            } else text += joinPrefix(doc.level(child)) + doc.text(child);
        }
    }
    flush();
    return text;
}

// link().title is '' for both absent and empty titles; the leading field run
// preserves that distinction. Do not inspect nested content for title fields.
/** @param {MausmarkDocument} doc @param {number} index */
function titlePresent(doc, index) {
    for (let child = index + 1; child < doc.subtreeEnd(index); child = doc.subtreeEnd(child)) {
        const type = doc.type(child);
        if (type === NodeType.TITLE) return true;
        if (type !== NodeType.URL && type !== NodeType.LABEL) break;
    }
    return false;
}

// Reference links arrive unresolved. Definitions can sit anywhere, including
// inside lists and quotes, so scan every node; the first definition of a label wins.
/** @param {MausmarkDocument} doc @param {ReferenceMatching} matching */
function collectDefinitions(doc, matching) {
    /** @type {Map<string, {url: string, title: string, titlePresent: boolean}>} */
    const definitions = new Map();
    for (let index = 0; index < doc.nodeCount; index += 1) {
        if (doc.type(index) !== NodeType.REF_DEF) continue;

        const {label, url, title} = doc.link(index);
        const key = normalizeReferenceLabel(label, matching);
        if (key === null) continue;
        if (!definitions.has(key)) {
            definitions.set(key, {url, title, titlePresent: titlePresent(doc, index)});
        }
    }
    return definitions;
}

// Where a LINK or IMAGE points, or null for a reference with no definition.
/**
 * @param {MausmarkDocument} doc
 * @param {number} index
 * @param {Map<string, {url: string, title: string, titlePresent: boolean}>} definitions
 * @param {ReferenceMatching} matching
 */
function resolve(doc, index, definitions, matching) {
    const {url, title, label, style} = doc.link(index);
    // Autolinks take entities but no backslash escapes.
    if (style === ReferenceStyle.AUTOLINK_EMAIL) {
        return {
            url: "mailto:" + decodeEntities(url),
            title: "", titlePresent: false
        };
    }
    if (style === ReferenceStyle.AUTOLINK_URI) {
        return {
            url: decodeEntities(url),
            title: "", titlePresent: false
        };
    }
    if (style === ReferenceStyle.INLINE) {
        return {
            url: unescapeLink(url),
            title: unescapeLink(title), titlePresent: titlePresent(doc, index)
        };
    }
    const key = normalizeReferenceLabel(label, matching);
    const definition = key === null ? undefined : definitions.get(key);
    if (!definition) return null;

    return {
        url: unescapeLink(definition.url),
        title: unescapeLink(definition.title), titlePresent: definition.titlePresent
    };
}

// Match escapes and references in the original source, never in decoded output.
// The browser percent-encodes URLs when it resolves them.
/** @param {string} text */
function unescapeLink(text) {
    return text.replace(/\\([!-/:-@[-`{-~])|&(?:#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[A-Za-z][A-Za-z0-9]{1,31});/g,
        (token, escaped) => escaped === undefined ? decodeEntity(token) : escaped);
}
