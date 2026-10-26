// Both engines use related mdast layouts. Softbreaks live in Text, HTML shares
// one variant, and list delimiters are absent from the public AST. Do not
// reparse source to hide missing metadata. Explicit work frames avoid adding
// an adapter recursion limit. The native parsers retain their own depth policy.
fn emit_nodes<'a>(stream: &mut Stream, nodes: &'a [Node<'a>], inline: bool) -> Result<(), String> {
    enum Work<'a> { Nodes(&'a [Node<'a>], bool), Items(&'a [ListItem<'a>]), Close }
    let mut work = vec![Work::Nodes(nodes, inline)];
    while let Some(next) = work.pop() {
        let (node, inline) = match next {
            Work::Close => { ck(unsafe { stream_close(stream) })?; continue; }
            Work::Items(items) => {
                if let Some((item, rest)) = items.split_first() {
                    work.push(Work::Items(rest));
                    ck(unsafe { stream_open(stream, 6) })?;
                    work.push(Work::Close);
                    work.push(Work::Nodes(&item.children, false));
                }
                continue;
            }
            Work::Nodes(nodes, inline) => {
                let Some((node, rest)) = nodes.split_first() else { continue; };
                work.push(Work::Nodes(rest, inline));
                (node, inline)
            }
        };
        let children = match node {
            Node::Paragraph(n) => { ck(unsafe { stream_open(stream, 2) })?; Some((&n.children[..], true)) }
            Node::Heading(n) => { ck(unsafe { stream_heading(stream, n.depth as c_int) })?; Some((&n.children[..], true)) }
            Node::BlockQuote(n) => { ck(unsafe { stream_open(stream, 4) })?; Some((&n.children[..], false)) }
            Node::List(n) => {
                let flags = u32::from(n.ordered) | if n.spread { 0 } else { 2 };
                ck(unsafe { stream_list(stream, flags, if n.ordered { n.start.unwrap_or(1) } else { 0 }) })?;
                work.push(Work::Close);
                work.push(Work::Items(&n.children));
                None
            }
            Node::ListItem(n) => { ck(unsafe { stream_open(stream, 6) })?; Some((&n.children[..], false)) }
            Node::Emphasis(n) => { ck(unsafe { stream_open(stream, 15) })?; Some((&n.children[..], true)) }
            Node::Strong(n) => { ck(unsafe { stream_open(stream, 16) })?; Some((&n.children[..], true)) }
            Node::Link(n) => {
                let title = n.title.unwrap_or("");
                ck(unsafe { stream_link(stream, 17, 1 | if n.title.is_some() { 2 } else { 0 },
                    n.url.as_ptr(), n.url.len(), title.as_ptr(), title.len()) })?;
                Some((&n.children[..], true))
            }
            Node::Image(n) => {
                let title = n.title.unwrap_or("");
                ck(unsafe { stream_link(stream, 18, 1 | if n.title.is_some() { 2 } else { 0 },
                    n.url.as_ptr(), n.url.len(), title.as_ptr(), title.len()) })?;
                if let Some(children) = image_children(n) {
                    Some((children, true))
                } else {
                    // Ox exposes flattened alt only. Rendering is possible, but
                    // nested alt structure cannot match the reference buffer.
                    if !n.alt.is_empty() { ck(unsafe { stream_text_append(stream, n.alt.as_ptr(), n.alt.len()) })?; }
                    ck(unsafe { stream_close(stream) })?;
                    None
                }
            }
            Node::Text(n) => {
                for (i, part) in n.value.split('\n').enumerate() {
                    if i != 0 { ck(unsafe { stream_leaf(stream, 11) })?; }
                    if !part.is_empty() { ck(unsafe { stream_text_append(stream, part.as_ptr(), part.len()) })?; }
                }
                None
            }
            Node::InlineCode(n) => { ck(unsafe { stream_text(stream, 13, n.value.as_ptr(), n.value.len()) })?; None }
            Node::Break(_) => { ck(unsafe { stream_leaf(stream, 12) })?; None }
            Node::ThematicBreak(_) => { ck(unsafe { stream_leaf(stream, 9) })?; None }
            Node::Html(n) => {
                ck(unsafe { stream_text(stream, if inline { 14 } else { 8 }, n.value.as_ptr(), n.value.len()) })?;
                None
            }
            Node::CodeBlock(n) => {
                let mut info = n.lang.unwrap_or("").to_owned();
                if let Some(meta) = n.meta { info.push(' '); info.push_str(meta); }
                ck(unsafe { stream_code_block(stream, info.as_ptr(), info.len(), n.value.as_ptr(), n.value.len()) })?;
                None
            }
            Node::Definition(_) => None,
            _ => return Err("extension node in CommonMark profile".into()),
        };
        if let Some((children, inline)) = children {
            work.push(Work::Close);
            work.push(Work::Nodes(children, inline));
        }
    }
    Ok(())
}
