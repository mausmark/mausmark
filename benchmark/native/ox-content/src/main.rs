use ox_content_allocator::Allocator;
use ox_content_ast::{Document, Node};
use ox_content_renderer::{HtmlRenderer, HtmlRendererOptions};
use ox_content_parser::{Parser, ParserOptions};
const NAME: &str = "ox-content";
fn options() -> ParserOptions { ParserOptions::default() }
fn image_children<'a>(_: &'a ox_content_ast::Image<'a>) -> Option<&'a [Node<'a>]> { None }
// CommonMark serialization: XHTML void tags and none of the renderer's
// additions (bare-URL autolinks, link targets); the hard-break string is its
// own option. Raw HTML passes through by default. Heading ids are always
// generated, with no option to turn them off, so that work stays in the timing
// and the agreement check ignores heading id attributes.
fn html_renderer() -> HtmlRenderer {
    HtmlRenderer::with_options(HtmlRendererOptions {
        xhtml: true, hard_break: "<br />\n".into(), autolink_urls: false, autolink_target_blank: false, link_target_blank: false,
        ..HtmlRendererOptions::new()
    })
}
fn render_html<'r>(renderer: &'r mut HtmlRenderer, doc: &Document<'_>) -> &'r str { renderer.render_borrowed(doc) }
include!("../../arena_runner.rs");
