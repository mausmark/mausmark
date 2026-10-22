// A small Unicode-text renderer. Copy it and tweak the node-to-element mapping.
//
//     import {createParser} from "mausmark"
//     import {renderToDom} from "./dom-example.js"
//
//     const parser = await createParser()
//     renderToDom(parser.parse(markdown), document.querySelector("article"))
//
// Assumes simple text, links and images. Reference labels match with toLowerCase();
// missing references fall back to content. Image descriptions should not contain references.
// For untrusted input, add your own URL-scheme policy
// before assigning href/src (javascript: is not blocked by this example).

import {Join, ListFlags, NodeType, ReferenceStyle} from "mausmark";

/** @import {MausmarkDocument} from "mausmark" */
/** @import {LinkFields} from "mausmark" */

/**
 * Append the rendered document to `parent`, leaving existing content intact.
 * @param {MausmarkDocument} doc
 * @param {ParentNode} parent
 */
export function renderToDom(doc, parent) {
    /** @type {Record<string, LinkFields>} */
    const references = Object.create(null);
    for (let index = 0; index < doc.nodeCount; index++) {
        if (doc.type(index) !== NodeType.REF_DEF) continue;
        const link = doc.link(index);
        references[link.label.toLowerCase()] ??= link; // first definition wins
    }

    /** @param {string} text @param {ParentNode} into */
    function text(text, into) {
        if (text) into.appendChild(document.createTextNode(text));
    }

    /** @param {number} index @param {ParentNode} into */
    function children(index, into) {
        for (const child of doc.children(index)) render(child, into);
    }

    /** @param {string} tag @param {number} index @param {ParentNode} into */
    function element(tag, index, into) {
        const el = document.createElement(tag);
        children(index, el);
        into.appendChild(el);
        return el;
    }

    /** @param {number} index @param {ParentNode} into */
    function render(index, into) {
        switch (doc.type(index)) {
        case NodeType.DOC:
        case NodeType.SPAN:
            children(index, into);
            return;
        case NodeType.BRACE_SPAN:
            // Omit the delimiters for a transparent container, or interpret
            // doc.text(index) yourself instead of traversing the children.
            text("{", into);
            children(index, into);
            text("}", into);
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
            // CommonMark ordered lists retain their starting digits.
            const start = doc.text(index);
            if (start !== "" && Number(start) !== 1) list.setAttribute("start", String(Number(start)));
            return;
        }
        case NodeType.LIST_ITEM: {
            const item = document.createElement("li");
            for (const child of doc.children(index)) {
                // Tight lists omit paragraph wrappers inside each item.
                if (!(doc.flags(index) & ListFlags.LOOSE) && doc.type(child) === NodeType.PARAGRAPH) {
                    children(child, item);
                } else {
                    render(child, item);
                }
            }
            into.appendChild(item);
            return;
        }
        case NodeType.CODE_BLOCK: {
            const code = document.createElement("code");
            // A fenced block's leading LABEL field holds its info string.
            const hasInfo = index + 1 < doc.subtreeEnd(index) && doc.type(index + 1) === NodeType.LABEL;
            const language = hasInfo ? doc.joinedText(index + 1).trim().split(/\s+/)[0] : "";
            if (language) code.className = "language-" + language;
            code.textContent = doc.joinedText(index);
            const pre = document.createElement("pre");
            pre.appendChild(code);
            into.appendChild(pre);
            return;
        }
        case NodeType.CODE_SPAN: {
            const code = document.createElement("code");
            code.textContent = doc.joinedText(index);
            into.appendChild(code);
            return;
        }
        case NodeType.THEMATIC_BREAK:
            into.appendChild(document.createElement("hr"));
            return;
        case NodeType.EMPH:
            element("em", index, into);
            return;
        case NodeType.STRONG:
            element("strong", index, into);
            return;
        case NodeType.LINK:
        case NodeType.IMAGE: {
            const image = doc.type(index) === NodeType.IMAGE;
            const raw = doc.link(index);
            const {style} = raw;
            const isReference = style === ReferenceStyle.FULL || style === ReferenceStyle.COLLAPSED || style === ReferenceStyle.SHORTCUT;
            const target = isReference ? references[raw.label.toLowerCase()] : raw;
            if (!target) {
                if (image) text(doc.joinedText(index), into);
                else children(index, into);
                return;
            }
            const {url, title} = target;
            const el = document.createElement(image ? "img" : "a");
            el.setAttribute(image ? "src" : "href", style === ReferenceStyle.AUTOLINK_EMAIL ? "mailto:" + url : url);
            if (title) el.setAttribute("title", title);
            if (image) el.setAttribute("alt", doc.joinedText(index));
            else children(index, el);
            into.appendChild(el);
            return;
        }
        case NodeType.HTML_BLOCK:
        case NodeType.HTML_INLINE:
        case NodeType.CUSTOM:
            // Other source-backed content stays text; customize as needed.
            text(doc.joinedText(index), into);
            return;
        case NodeType.TEXT:
        case NodeType.LITERAL_TEXT: {
            const join = doc.level(index);
            text((join === Join.NL ? "\n" : join === Join.SPACE ? " " : "") + doc.text(index), into);
            return;
        }
        case NodeType.HARD_BREAK:
            into.appendChild(document.createElement("br"));
            return;
        // REF_DEFS and REF_DEF produce no output.
        }
    }

    render(0, parent);
}
