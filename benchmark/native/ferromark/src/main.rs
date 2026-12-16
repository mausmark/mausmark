use ferromark::{Allocator, Parser, ParserOptions};
use ferromark::ast::{Document, Node};
use ferromark::{HtmlRenderer, HtmlRendererOptions};
const NAME: &str = "ferromark";
fn options() -> ParserOptions {
    ParserOptions { image_alt_content: true, ..ParserOptions::commonmark() }
}
fn image_children<'a>(image: &'a ferromark::ast::Image<'a>) -> Option<&'a [Node<'a>]> {
    image.alt_content.as_ref().map(|alt| alt.children.as_slice())
}
// CommonMark serialization: XHTML void tags (the hard-break string is its own
// option) and none of the renderer's
// additions (bare-URL autolinks, link targets, heading ids, callouts, fence
// metadata attributes). Raw HTML passes through by default.
fn html_renderer() -> HtmlRenderer {
    HtmlRenderer::with_options(HtmlRendererOptions {
        xhtml: true, hard_break: "<br />\n".into(), autolink_urls: false, autolink_target_blank: false, link_target_blank: false,
        heading_ids: false, callouts: false, code_fence_metadata: false, ..HtmlRendererOptions::new()
    })
}
fn render_html<'r>(renderer: &'r mut HtmlRenderer, doc: &Document<'_>) -> &'r str { renderer.render_borrowed(doc) }
include!("../../arena_runner.rs");
