// Both engines use related mdast layouts. Softbreaks live in Text, HTML shares
// one variant, and list delimiters are absent from the public AST. Do not
// reparse source to hide missing metadata.
//
// A plain recursive walk: both parsers bound nesting themselves (Ferromark's
// and Ox Content's max_nesting_depth), so recursion depth follows their policy.
// MAX_DEPTH only turns a runaway into an error instead of a stack overflow; it
// is far above anything either parser produces. An explicit work stack was
// measurably slower than recursion here.
const MAX_DEPTH: usize = 4096;

fn emit_nodes<'a>(stream: &mut Stream, nodes: &'a [Node<'a>], inline: bool) -> Result<(), String> {
    emit_children(stream, nodes, inline, 0)
}

fn emit_children<'a>(stream: &mut Stream, nodes: &'a [Node<'a>], inline: bool, depth: usize) -> Result<(), String> {
    if depth > MAX_DEPTH { return Err("nesting deeper than the adapter supports".into()); }
    for node in nodes { emit_node(stream, node, inline, depth)?; }
    Ok(())
}

fn emit_container<'a>(stream: &mut Stream, open: c_int, children: &'a [Node<'a>], inline: bool, depth: usize) -> Result<(), String> {
    if open != 0 { ck(unsafe { stream_open(stream, open) })?; }
    emit_children(stream, children, inline, depth + 1)?;
    ck(unsafe { stream_close(stream) })
}

fn emit_node<'a>(stream: &mut Stream, node: &'a Node<'a>, inline: bool, depth: usize) -> Result<(), String> {
    match node {
        Node::Paragraph(n) => emit_container(stream, 2, &n.children, true, depth),
        Node::Heading(n) => {
            ck(unsafe { stream_heading(stream, n.depth as c_int) })?;
            emit_container(stream, 0, &n.children, true, depth)
        }
        Node::BlockQuote(n) => emit_container(stream, 4, &n.children, false, depth),
        Node::List(n) => {
            let flags = u32::from(n.ordered) | if n.spread { 0 } else { 2 };
            ck(unsafe { stream_list(stream, flags, if n.ordered { n.start.unwrap_or(1) } else { 0 }) })?;
            for item in n.children.iter() { emit_container(stream, 6, &item.children, false, depth + 1)?; }
            ck(unsafe { stream_close(stream) })
        }
        Node::ListItem(n) => emit_container(stream, 6, &n.children, false, depth),
        Node::Emphasis(n) => emit_container(stream, 15, &n.children, true, depth),
        Node::Strong(n) => emit_container(stream, 16, &n.children, true, depth),
        Node::Link(n) => {
            let title = n.title.unwrap_or("");
            ck(unsafe { stream_link(stream, 17, 1 | if n.title.is_some() { 2 } else { 0 },
                n.url.as_ptr(), n.url.len(), title.as_ptr(), title.len()) })?;
            emit_container(stream, 0, &n.children, true, depth)
        }
        Node::Image(n) => {
            let title = n.title.unwrap_or("");
            ck(unsafe { stream_link(stream, 18, 1 | if n.title.is_some() { 2 } else { 0 },
                n.url.as_ptr(), n.url.len(), title.as_ptr(), title.len()) })?;
            if let Some(children) = image_children(n) {
                return emit_container(stream, 0, children, true, depth);
            }
            // Ox exposes flattened alt only. Rendering is possible, but
            // nested alt structure cannot match the reference buffer.
            if !n.alt.is_empty() { ck(unsafe { stream_text_append(stream, n.alt.as_ptr(), n.alt.len()) })?; }
            ck(unsafe { stream_close(stream) })
        }
        Node::Text(n) => {
            // Soft breaks are LFs inside mdast text. The memchr crate (both
            // engines' own dependency) finds them with SIMD; str::split would
            // use the standard library's scalar search.
            let bytes = n.value.as_bytes();
            let mut start = 0;
            for newline in memchr::memchr_iter(b'\n', bytes) {
                if newline > start { ck(unsafe { stream_text_append(stream, bytes[start..].as_ptr(), newline - start) })?; }
                ck(unsafe { stream_leaf(stream, 11) })?;
                start = newline + 1;
            }
            if bytes.len() > start { ck(unsafe { stream_text_append(stream, bytes[start..].as_ptr(), bytes.len() - start) })?; }
            Ok(())
        }
        Node::InlineCode(n) => ck(unsafe { stream_text(stream, 13, n.value.as_ptr(), n.value.len()) }),
        Node::Break(_) => ck(unsafe { stream_leaf(stream, 12) }),
        Node::ThematicBreak(_) => ck(unsafe { stream_leaf(stream, 9) }),
        Node::Html(n) => ck(unsafe { stream_text(stream, if inline { 14 } else { 8 }, n.value.as_ptr(), n.value.len()) }),
        Node::CodeBlock(n) => {
            let lang = n.lang.unwrap_or("");
            // The info string is one slice unless metadata was split off it.
            let joined;
            let info = match n.meta {
                Some(meta) => { joined = format!("{lang} {meta}"); joined.as_str() }
                None => lang,
            };
            ck(unsafe { stream_code_block(stream, info.as_ptr(), info.len(), n.value.as_ptr(), n.value.len()) })
        }
        Node::Definition(_) => Ok(()),
        _ => Err("extension node in CommonMark profile".into()),
    }
}
