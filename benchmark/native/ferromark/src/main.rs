use ferromark::{Allocator, Parser, ParserOptions};
use ferromark::ast::{Node, ListItem};
const NAME: &str = "ferromark";
fn options() -> ParserOptions {
    ParserOptions { image_alt_content: true, ..ParserOptions::commonmark() }
}
fn image_children<'a>(image: &'a ferromark::ast::Image<'a>) -> Option<&'a [Node<'a>]> {
    image.alt_content.as_ref().map(|alt| alt.children.as_slice())
}
include!("../../arena_runner.rs");
