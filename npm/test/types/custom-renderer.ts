import {
  ListFlags,
  NodeType,
  type MausmarkDocument,
} from 'mausmark';
import { normalizeReferenceLabel, type ReferenceMatching } from 'mausmark/references';

const matching: ReferenceMatching = 'commonmark';
export const referenceKey: string | null = normalizeReferenceLabel('ẞ', matching);
// @ts-expect-error lookup policies are explicit, not arbitrary strings
normalizeReferenceLabel('x', 'implicit');

// A consumer can keep rendering state outside the AST and dispatch by node index.
export type IndexedRenderer<Output> = (
  document: MausmarkDocument,
  index: number,
  renderChildren: () => Output[],
) => Output;

export type RendererTable<Output> = Partial<Record<NodeType, IndexedRenderer<Output>>>;

// This fixture deliberately has no runtime dependency on a renderer framework.
export function renderNode(document: MausmarkDocument, index: number): string {
  const children = () => [...document.children(index)].map(child => renderNode(document, child)).join('');
  switch (document.type(index)) {
    case NodeType.DOC:
    case NodeType.SPAN:
      return children();
    case NodeType.BRACE_SPAN:
      // Or interpret document.text(index) and skip children entirely.
      return `{${children()}}`;
    case NodeType.PARAGRAPH:
      return `<p>${children()}</p>`;
    case NodeType.TEXT:
      return document.text(index);
    case NodeType.CODE_SPAN:
      return `<code>${document.joinedText(index)}</code>`;
    case NodeType.LIST: {
      const tag = document.flags(index) & ListFlags.ORDERED ? 'ol' : 'ul';
      return `<${tag}>${children()}</${tag}>`;
    }
    case NodeType.LINK: {
      const {url} = document.link(index);
      return `<a href="${url}">${children()}</a>`;
    }
    case NodeType.MATH:
      return `<span>${document.joinedText(index)}</span>`;
    case NodeType.MATH_BLOCK:
      return `<div>${document.joinedText(index)}</div>`;
    case NodeType.WIKILINK: {
      const {url: target} = document.link(index);
      return `<a href="${encodeURIComponent(target)}">${children() || target}</a>`;
    }
    default:
      return children();
  }
}
