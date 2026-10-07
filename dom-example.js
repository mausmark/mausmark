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

/** @import {MausmarkDocument} from "mausmark" */

/**
 * Append the rendered document to `parent`.
 * @param {MausmarkDocument} doc
 * @param {ParentNode} parent
 */
export function renderToDom(doc, parent) {
    const definitions = collectDefinitions(doc);

    /** @param {number} index @param {ParentNode} into */
    function children(index, into) {
        for (const child of doc.children(index)) {
            render(child, into);
        }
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
            into.append("![" + plainText(doc, index));
        } else {
            into.append("[");
            children(index, into);
        }
        into.append("]");
        if (style === ReferenceStyle.FULL) {
            into.append("[" + decodeEntities(label) + "]");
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
            const target = resolve(doc, index, definitions);
            if (!target) {
                literalReference(index, into);
                return;
            }
            const a = document.createElement("a");
            a.setAttribute("href", target.url);
            if (target.title) {
                a.setAttribute("title", target.title);
            }
            children(index, a);
            into.append(a);
            return;
        }
        case NodeType.IMAGE: {
            const target = resolve(doc, index, definitions);
            if (!target) {
                literalReference(index, into);
                return;
            }
            const img = document.createElement("img");
            img.setAttribute("src", target.url);
            img.setAttribute("alt", plainText(doc, index));
            if (target.title) {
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

// A <textarea>'s content is RCDATA: assigning innerHTML decodes character
// references but never creates elements, whatever the input.
/** @param {string} text */
function decodeEntities(text) {
    if (!text.includes("&")) {
        return text;
    }
    const area = document.createElement("textarea");
    area.innerHTML = text;
    return area.value;
}

// Alt text is the plain text of an image's content, with markup dropped.
/** @param {MausmarkDocument} doc @param {number} index @returns {string} */
function plainText(doc, index) {
    let text = "";
    for (const child of doc.children(index)) {
        const type = doc.type(child);
        if (type === NodeType.TEXT) {
            text += joinPrefix(doc.level(child)) + decodeEntities(doc.text(child));
        } else if (type === NodeType.LITERAL_TEXT) {
            text += doc.text(child);
        } else if (type === NodeType.CODE_SPAN) {
            text += doc.joinedText(child);
        } else {
            text += plainText(doc, child);
        }
    }
    return text;
}

// Reference links arrive unresolved. Definitions can sit anywhere, including
// inside lists and quotes, so scan every node; the first definition of a label wins.
/** @param {MausmarkDocument} doc */
function collectDefinitions(doc) {
    /** @type {Map<string, {url: string, title: string}>} */
    const definitions = new Map();
    for (let index = 0; index < doc.nodeCount; index += 1) {
        if (doc.type(index) !== NodeType.REF_DEF) continue;

        const {label, url, title} = doc.link(index);
        const key = normalizeLabel(label);
        if (!definitions.has(key)) {
            definitions.set(key, {url, title});
        }
    }
    return definitions;
}

// CommonMark matches labels under full Unicode case folding; toLowerCase() is
// the approximation.
/** @param {string} label */
function normalizeLabel(label) {
    return label.trim().replace(/\s+/g, " ").toLowerCase();
}

// Where a LINK or IMAGE points, or null for a reference with no definition.
/**
 * @param {MausmarkDocument} doc
 * @param {number} index
 * @param {Map<string, {url: string, title: string}>} definitions
 */
function resolve(doc, index, definitions) {
    const {url, title, label, style} = doc.link(index);
    // Autolinks take entities but no backslash escapes.
    if (style === ReferenceStyle.AUTOLINK_EMAIL) {
        return {
            url: "mailto:" + decodeEntities(url),
            title: ""
        };
    }
    if (style === ReferenceStyle.AUTOLINK_URI) {
        return {
            url: decodeEntities(url),
            title: ""
        };
    }
    if (style === ReferenceStyle.INLINE) {
        return {
            url: unescapeLink(url),
            title: unescapeLink(title)
        };
    }
    const definition = definitions.get(normalizeLabel(label));
    if (!definition) return null;

    return {
        url: unescapeLink(definition.url),
        title: unescapeLink(definition.title)
    };
}

// Destinations and titles are raw source: drop backslash escapes, decode
// entities. The browser percent-encodes the URL when it resolves it.
// WIP — it’s weird to expose this in a tree, it’s likely will change
/** @param {string} text */
function unescapeLink(text) {
    return decodeEntities(text.replace(/\\([!-/:-@[-`{-~])/g, "$1"));
}
