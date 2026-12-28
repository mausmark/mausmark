// A small DOM renderer showing how to walk the tree. It is a starting point,
// not a package export or a complete renderer: copy it and tweak the
// node-to-element switch.
//
//     import {createParser} from "mausmark"
//     import {renderToDom} from "./dom-example.js"
//
//     const parser = await createParser()
//     renderToDom(parser.parse(markdown), document.querySelector("article"))
//
// Code goes in through textContent, mixed content through text nodes, and
// link/image fields through setAttribute, so nothing is escaped by hand.
//
// Limitations:
// - Reference labels match with toLowerCase(), not Unicode case folding and
//   whitespace collapse; see normalizeReferenceLabel in mausmark/references.
// - Image descriptions are read as plain text; a reference nested in one is
//   not resolved.
// - Empty and absent titles are both omitted.
// - Entities and backslash escapes are not decoded.
// - No URL-scheme policy: javascript: URLs pass through to href/src. Add one
//   before rendering untrusted input.

import {Join, ListFlags, NodeType, ReferenceStyle} from "mausmark";

const tableAlign = ["", "left", "center", "right"];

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
    for (let index = 0; index < doc.nodeCount; index += 1) {
        if (doc.type(index) !== NodeType.REF_DEF) continue;
        const link = doc.link(index);
        references[link.label.toLowerCase()] ??= link; // first definition wins
    }

    /** @param {string} text @param {ParentNode} into */
    function text(text, into) {
        if (text) {
            into.appendChild(document.createTextNode(text));
        }
    }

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
        into.appendChild(el);
        return el;
    }

    /** @param {number} index @param {ParentNode} into */
    function render(index, into) {
        const type = doc.type(index);
        switch (type) {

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

        case NodeType.TABLE: {
            const table = document.createElement("table");
            const rows = doc.children(index)[Symbol.iterator]();
            const first = rows.next();
            if (!first.done) {
                const columns = Array.from(doc.children(first.value));
                const head = document.createElement("thead");
                const header = document.createElement("tr");
                for (const column of columns) {
                    const cell = document.createElement("th");
                    const align = tableAlign[doc.level(column)];
                    if (align) cell.setAttribute("align", align);
                    children(column, cell);
                    header.appendChild(cell);
                }
                head.appendChild(header);
                table.appendChild(head);
                let row = rows.next();
                if (!row.done) {
                    const body = document.createElement("tbody");
                    do {
                        const tr = document.createElement("tr");
                        const cells = doc.children(row.value)[Symbol.iterator]();
                        for (const column of columns) {
                            const cell = document.createElement("td");
                            const align = tableAlign[doc.level(column)];
                            if (align) cell.setAttribute("align", align);
                            const source = cells.next();
                            if (!source.done) children(source.value, cell);
                            tr.appendChild(cell);
                        }
                        body.appendChild(tr);
                        row = rows.next();
                    } while (!row.done);
                    table.appendChild(body);
                }
            }
            into.appendChild(table);
            return;
        }

        case NodeType.LIST: {
            const list = element((doc.flags(index) & ListFlags.ORDERED) ? "ol" : "ul", index, into);
            // CommonMark ordered lists retain their starting digits.
            const start = doc.text(index);
            if (start !== "" && Number(start) !== 1) {
                list.setAttribute("start", String(Number(start)));
            }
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
            {
                const hasInfo = (index + 1 < doc.subtreeEnd(index)) && (doc.type(index + 1) === NodeType.LABEL);
                const language = (
                    hasInfo
                    ? doc.joinedText(index + 1).trim().split(/\s+/)[0]
                    : ""
                );
                if (language) {
                    code.className = "language-" + language;
                }
            }

            // Lines carry no line ending; the last one's is implied.
            let content = "";
            let lines = false;
            for (const child of doc.children(index)) {
                if (doc.type(child) === NodeType.LABEL) continue;
                const join = doc.level(child);
                content += (join === Join.NL ? "\n" : (join === Join.SPACE ? " " : "")) + doc.text(child);
                lines = true;
            }
            code.textContent = lines ? content + "\n" : "";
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
            const target = (
                isReference
                ? references[raw.label.toLowerCase()]
                : raw
            );

            if (!target) {
                // An undefined reference is not a link: put its brackets back as text.
                if (image) {
                    text("![" + doc.joinedText(index), into);
                } else {
                    text("[", into);
                    children(index, into);
                }
                // Markdown allows blanks between the brackets; as text they show.
                const gap = " ".repeat(doc.flags(index));

                text(
                    (
                        style === ReferenceStyle.FULL
                        ?  "]" + gap + "[" + raw.label + "]"
                        : (
                            style === ReferenceStyle.COLLAPSED
                            ? "]" + gap + "[]"
                            : "]"
                        )
                    ),
                    into
                );
                return;
            }

            const {url, title} = target;
            const el = document.createElement(image ? "img" : "a");
            el.setAttribute(
                image ? "src" : "href",
                (
                    style === ReferenceStyle.AUTOLINK_EMAIL
                    ? "mailto:" + url
                    : url
                )
            );

            if (title) el.setAttribute("title", title);

            if (image) {
                el.setAttribute("alt", doc.joinedText(index));
            } else {
                children(index, el);
            }

            into.appendChild(el);
            return;
        }

        // Only with ParseMode.MATH: hand the source to KaTeX, MathJax, etc.
        case NodeType.MATH:
        case NodeType.MATH_BLOCK: {
            const block = type === NodeType.MATH_BLOCK;
            const math = document.createElement(block ? "div" : "span");
            math.className = block || doc.level(index) ? "math display" : "math inline";
            math.textContent = doc.joinedText(index);
            into.appendChild(math);
            return;
        }

        // Only with ParseMode.WIKILINK. The target is a name: replace this
        // href with your own lookup, and show an embed (level 1) as you like.
        case NodeType.WIKILINK: {
            const target = doc.link(index).url;
            const el = element("a", index, into);
            el.className = doc.level(index) ? "wikilink embed" : "wikilink";
            el.setAttribute("href", encodeURIComponent(target)
                .replace(/[!'()*]/g, c => "%" + c.charCodeAt(0).toString(16).toUpperCase())
                .replace(/%2F/g, "/").replace(/%23/g, "#").replace(/^\/\//, "/%2F"));
            if (!el.childNodes.length) text(target, el);
            return;
        }

        case NodeType.HTML_BLOCK:
        case NodeType.HTML_INLINE:
            // Other source-backed content stays text; customize as needed. A
            // tag spanning lines is one chunk per line, later ones led by Join.NL.
            text((doc.level(index) === Join.NL ? "\n" : "") + doc.joinedText(index), into);
            return;
        case NodeType.CUSTOM:
            // Lines carry no line ending; the last one's is implied.
            text(doc.subtreeEnd(index) > index + 1 ? doc.joinedText(index) + "\n" : "", into);
            return;

        case NodeType.TEXT:
        case NodeType.LITERAL_TEXT: {
            const join = doc.level(index);
            text((join === Join.NL ? "\n" : (join === Join.SPACE ? " " : "")) + doc.text(index), into);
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
