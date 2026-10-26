use ox_content_allocator::Allocator;
use ox_content_ast::{Node, ListItem};
use ox_content_parser::{Parser, ParserOptions};
const NAME: &str = "ox-content";
fn options() -> ParserOptions { ParserOptions::default() }
fn image_children<'a>(_: &'a ox_content_ast::Image<'a>) -> Option<&'a [Node<'a>]> { None }
include!("../../arena_runner.rs");
