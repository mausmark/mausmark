use comrak::nodes::{AstNode, ListDelimType, ListType, NodeValue};
use comrak::{format_html, parse_document, Arena, Options};
use std::ffi::{c_int, c_uchar, c_uint};
use std::fs;
use std::ptr;
use std::time::Instant;

include!("../../timing.rs");

#[repr(C)]
struct Stream {
    data: *mut c_uchar,
    len: usize,
    reserved: usize,
    overflow: c_int,
    text_at: usize,
    text_end: usize,
}

#[repr(C)]
struct StreamResult {
    stream: Stream,
    error: c_int,
}

extern "C" {
    fn stream_init(stream: *mut Stream, input_len: usize) -> c_int;
    fn stream_free(stream: *mut Stream);
    fn stream_open(stream: *mut Stream, kind: c_int) -> c_int;
    fn stream_close(stream: *mut Stream) -> c_int;
    fn stream_leaf(stream: *mut Stream, kind: c_int) -> c_int;
    fn stream_text(stream: *mut Stream, kind: c_int, data: *const c_uchar, len: usize) -> c_int;
    fn stream_text_append(stream: *mut Stream, data: *const c_uchar, len: usize) -> c_int;
    fn stream_heading(stream: *mut Stream, level: c_int) -> c_int;
    fn stream_list(stream: *mut Stream, flags: c_uint, start: u32) -> c_int;
    fn stream_code_block(stream: *mut Stream, info: *const c_uchar, info_len: usize,
                         literal: *const c_uchar, literal_len: usize) -> c_int;
    fn stream_link(stream: *mut Stream, kind: c_int, flags: c_uint, url: *const c_uchar, url_len: usize,
                   title: *const c_uchar, title_len: usize) -> c_int;
    fn stream_traverse(stream: *const Stream, checksum: *mut u64, records: *mut u64) -> c_int;
    fn stream_validate(stream: *const Stream) -> c_int;
    fn stream_render_html(stream: *const Stream, html: *mut *mut c_uchar, len: *mut usize) -> c_int;
    fn stream_render_free(html: *mut c_uchar);
    fn stream_from_cmark(source: *const c_uchar, len: usize) -> StreamResult;
}

const S_DOCUMENT: c_int = 1;
const S_PARAGRAPH: c_int = 2;
const S_BLOCK_QUOTE: c_int = 4;
const S_ITEM: c_int = 6;
const S_HTML_BLOCK: c_int = 8;
const S_THEMATIC_BREAK: c_int = 9;
const S_SOFTBREAK: c_int = 11;
const S_LINEBREAK: c_int = 12;
const S_CODE: c_int = 13;
const S_HTML_INLINE: c_int = 14;
const S_EMPH: c_int = 15;
const S_STRONG: c_int = 16;
const S_LINK: c_int = 17;
const S_IMAGE: c_int = 18;
const S_LIST_ORDERED: c_uint = 1;
const S_LIST_TIGHT: c_uint = 2;
const S_LIST_PAREN: c_uint = 4;
const S_LINK_HAS_URL: c_uint = 1;
const S_LINK_HAS_TITLE: c_uint = 2;

impl Stream {
    fn new(input_len: usize) -> Result<Self, String> {
        let mut stream = Self {
            data: ptr::null_mut(), len: 0, reserved: 0, overflow: 0, text_at: 0, text_end: 0,
        };
        ck(unsafe { stream_init(&mut stream, input_len) })?;
        Ok(stream)
    }

    fn bytes(&self) -> &[u8] {
        unsafe { std::slice::from_raw_parts(self.data, self.len) }
    }
}

impl Drop for Stream {
    fn drop(&mut self) {
        unsafe { stream_free(self) };
    }
}

fn ck(ok: c_int) -> Result<(), String> {
    if ok == 0 { Err("stream write failed".into()) } else { Ok(()) }
}

struct Document {
    text: String,
}

fn load_documents(list: &str) -> Result<(Vec<Document>, usize), String> {
    let paths = fs::read_to_string(list).map_err(|error| error.to_string())?;
    let mut total = 0;
    let mut documents = Vec::new();
    for path in paths.lines().filter(|path| !path.is_empty()) {
        let text = fs::read_to_string(path).map_err(|error| format!("{path}: {error}"))?;
        total += text.len();
        documents.push(Document { text });
    }
    Ok((documents, total))
}

// Use Comrak's own AST as scratch, without cloning nodes or constructing a
// cmark tree. Leaves already carry decoded text and resolved destinations.
// The public AST cannot distinguish absent from explicitly empty link titles;
// preserve that limitation in agreement scores rather than reparsing the input.
fn emit_node<'a>(stream: &mut Stream, node: &'a AstNode<'a>, entering: bool) -> Result<(), String> {
    let data = node.data.borrow();
    if !entering {
        return match data.value {
            NodeValue::Document | NodeValue::Paragraph | NodeValue::Heading(_)
            | NodeValue::BlockQuote | NodeValue::List(_) | NodeValue::Item(_)
            | NodeValue::Emph(_) | NodeValue::Strong(_) | NodeValue::Link(_) | NodeValue::Image(_) =>
                ck(unsafe { stream_close(stream) }),
            _ => Ok(()),
        };
    }
    match &data.value {
        NodeValue::Document => ck(unsafe { stream_open(stream, S_DOCUMENT) }),
        NodeValue::Paragraph => ck(unsafe { stream_open(stream, S_PARAGRAPH) }),
        NodeValue::Heading(heading) => ck(unsafe { stream_heading(stream, heading.level as c_int) }),
        NodeValue::BlockQuote => ck(unsafe { stream_open(stream, S_BLOCK_QUOTE) }),
        NodeValue::List(list) => {
            let ordered = list.list_type == ListType::Ordered;
            let flags = if ordered { S_LIST_ORDERED } else { 0 }
                | if list.tight { S_LIST_TIGHT } else { 0 }
                | if list.delimiter == ListDelimType::Paren { S_LIST_PAREN } else { 0 };
            let start = if ordered { u32::try_from(list.start).map_err(|_| "list start overflow")? } else { 0 };
            ck(unsafe { stream_list(stream, flags, start) })
        }
        NodeValue::Item(_) => ck(unsafe { stream_open(stream, S_ITEM) }),
        NodeValue::CodeBlock(code) => ck(unsafe {
            stream_code_block(stream, code.info.as_ptr(), code.info.len(), code.literal.as_ptr(), code.literal.len())
        }),
        NodeValue::HtmlBlock(html) => ck(unsafe {
            stream_text(stream, S_HTML_BLOCK, html.literal.as_ptr(), html.literal.len())
        }),
        NodeValue::ThematicBreak(_) => ck(unsafe { stream_leaf(stream, S_THEMATIC_BREAK) }),
        NodeValue::Text(text) => ck(unsafe { stream_text_append(stream, text.as_ptr(), text.len()) }),
        NodeValue::SoftBreak => ck(unsafe { stream_leaf(stream, S_SOFTBREAK) }),
        NodeValue::LineBreak => ck(unsafe { stream_leaf(stream, S_LINEBREAK) }),
        NodeValue::Code(code) => ck(unsafe {
            stream_text(stream, S_CODE, code.literal.as_ptr(), code.literal.len())
        }),
        NodeValue::HtmlInline(html) => ck(unsafe { stream_text(stream, S_HTML_INLINE, html.as_ptr(), html.len()) }),
        NodeValue::Emph(_) => ck(unsafe { stream_open(stream, S_EMPH) }),
        NodeValue::Strong(_) => ck(unsafe { stream_open(stream, S_STRONG) }),
        NodeValue::Link(link) | NodeValue::Image(link) => {
            let kind = if matches!(data.value, NodeValue::Image(_)) { S_IMAGE } else { S_LINK };
            let flags = S_LINK_HAS_URL | if link.title.is_empty() { 0 } else { S_LINK_HAS_TITLE };
            ck(unsafe {
                stream_link(stream, kind, flags, link.url.as_ptr(), link.url.len(), link.title.as_ptr(), link.title.len())
            })
        }
        _ => Err("extension node in CommonMark profile".into()),
    }
}

fn stream_document(source: &str) -> Result<Stream, String> {
    let mut stream = Stream::new(source.len())?;
    let arena = Arena::new();
    let root = parse_document(&arena, source, &Options::default());
    // Iterative traversal avoids imposing an adapter recursion limit.
    let mut node = root;
    let mut entering = true;
    loop {
        emit_node(&mut stream, node, entering)?;
        if entering {
            if let Some(child) = node.first_child() {
                node = child;
                continue;
            }
            entering = false;
        } else if std::ptr::eq(node, root) {
            break;
        } else if let Some(next) = node.next_sibling() {
            node = next;
            entering = true;
        } else {
            node = node.parent().ok_or("node without parent")?;
        }
    }
    // Arena/scratch-tree teardown is inside the headline build, as for cmark.
    Ok(stream)
}

fn mix(checksum: u64, value: u64) -> u64 {
    checksum ^ value.wrapping_add(0x9e3779b97f4a7c15)
        .wrapping_add(checksum << 6).wrapping_add(checksum >> 2)
}

// Native AST diagnostic: only parse time goes in the rate. Walk the retained
// tree and destroy its arena after timing, matching cmark's native diagnostic.
fn native_once(documents: &[Document]) -> (f64, u64, u64) {
    let mut seconds = 0.0;
    let mut records = 0;
    let mut checksum = 1469598103934665603u64;
    for document in documents {
        let options = Options::default();
        let started = Instant::now();
        let arena = Arena::new();
        let root = parse_document(&arena, &document.text, &options);
        seconds += started.elapsed().as_secs_f64();
        for node in root.descendants().skip(1) {
            records += 1;
            let data = node.data.borrow();
            let len = match &data.value {
                NodeValue::Text(text) => text.len(),
                NodeValue::Code(code) => code.literal.len(),
                NodeValue::CodeBlock(code) => code.literal.len() + code.info.len(),
                NodeValue::HtmlInline(html) => html.len(),
                NodeValue::HtmlBlock(html) => html.literal.len(),
                NodeValue::Link(link) | NodeValue::Image(link) => link.url.len() + link.title.len(),
                _ => 0,
            };
            checksum = checksum.wrapping_mul(1099511628211) ^ len as u64;
        }
    }
    (seconds, records, checksum)
}

// Comrak's own HTML formatter with raw HTML allowed (`render.unsafe`), into one
// String reused across documents. Comrak's typed arena cannot be reset, so each
// document gets a fresh one, as markdown_to_html does.
fn html_options() -> Options<'static> {
    let mut options = Options::default();
    options.render.r#unsafe = true;
    options
}

fn html_document<'o>(out: &'o mut String, options: &Options, source: &str) -> Result<&'o str, String> {
    out.clear();
    let arena = Arena::new();
    let root = parse_document(&arena, source, options);
    format_html(root, options, out).map_err(|e| e.to_string())?;
    Ok(out)
}

fn html_sample(documents: &[Document], total: usize, target: f64) -> Result<(), String> {
    let (options, mut out, mut html_bytes) = (html_options(), String::new(), 0);
    let passes = timed_passes(target, |_| {
        let started = Instant::now();
        let mut bytes = 0;
        for document in documents { bytes += html_document(&mut out, &options, &document.text)?.len(); }
        let seconds = started.elapsed().as_secs_f64();
        html_bytes = bytes;
        Ok(seconds)
    })?;
    println!("{{\"implementation\":\"comrak\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"htmlBytes\":{}}}",
        documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()), html_bytes);
    Ok(())
}

fn native_sample(documents: &[Document], total: usize, target: f64) -> Result<(), String> {
    let (mut records, mut checksum) = (0, 0);
    let passes = timed_passes(target, |timed| {
        let sample = native_once(documents);
        if timed { records = sample.1; checksum = mix(checksum, sample.2); }
        Ok(sample.0)
    })?;
    println!("{{\"implementation\":\"comrak\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"nativeRecords\":{},\"nativeChecksum\":\"{:016x}\",\"nativePayloadBytes\":0}}",
        documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()), records, checksum);
    Ok(())
}

fn stream_correctness(markdown: &[Document], expected: &[Document]) -> Result<(Vec<usize>, usize, Vec<usize>), String> {
    if markdown.len() != expected.len() { return Err("correctness lists differ in length".into()); }
    let (mut html_misses, mut invalid, mut stream_misses) = (Vec::new(), 0, Vec::new());
    for (index, (source, wanted)) in markdown.iter().zip(expected).enumerate() {
        let stream = match stream_document(&source.text) {
            Ok(stream) => stream,
            Err(_) => { invalid += 1; continue; }
        };
        if unsafe { stream_validate(&stream) } == 0 { invalid += 1; continue; }
        let mut html = ptr::null_mut();
        let mut len = 0;
        if unsafe { stream_render_html(&stream, &mut html, &mut len) } == 0 {
            invalid += 1;
            continue;
        }
        let rendered = unsafe { std::slice::from_raw_parts(html, len) };
        let matches = rendered == wanted.text.as_bytes();
        if !matches { html_misses.push(index + 1); }
        if !matches && std::env::var_os("MAUSMARK_BENCH_FAILURES").is_some() {
            eprintln!("stream mismatch: example {}\nexpected: {:?}\nactual: {:?}", index + 1, wanted.text, String::from_utf8_lossy(rendered));
        }
        unsafe { stream_render_free(html) };
        let reference = unsafe { stream_from_cmark(source.text.as_ptr(), source.text.len()) };
        if reference.error != 0 { return Err(format!("cmark reference failed: example {}", index + 1)); }
        if stream.bytes() != reference.stream.bytes() { stream_misses.push(index + 1); }
        // reference.stream is released by Drop, through the same C stream_free.
    }
    Ok((html_misses, invalid, stream_misses))
}

#[derive(Default)]
struct Cycle {
    build: f64,
    traversal: f64,
    destruction: f64,
    retained: usize,
    capacity: usize,
    allocations: u64,
    records: u64,
    checksum: u64,
    stream_checksum: u64,
}

// Keep every stream alive together, then traverse/free them through exactly the
// same C consumers as the other runners. No HTML rendering in the timed loop.
fn run_cycle(documents: &[Document]) -> Result<Cycle, String> {
    let mut cycle = Cycle::default();
    let started = Instant::now();
    let mut streams = Vec::with_capacity(documents.len());
    for document in documents { streams.push(stream_document(&document.text)?); }
    cycle.build = started.elapsed().as_secs_f64();
    for stream in &streams {
        cycle.retained += stream.len;
        cycle.capacity += stream.reserved;
        cycle.allocations += 1;
    }
    let started = Instant::now();
    for stream in &streams {
        let (mut checksum, mut records) = (0, 0);
        ck(unsafe { stream_traverse(stream, &mut checksum, &mut records) })?;
        cycle.records += records;
        cycle.checksum = mix(cycle.checksum, checksum);
    }
    cycle.traversal = started.elapsed().as_secs_f64();
    for stream in &streams {
        let mut hash = 1469598103934665603u64;
        for byte in stream.bytes() { hash = hash.wrapping_mul(1099511628211) ^ *byte as u64; }
        cycle.stream_checksum = mix(cycle.stream_checksum, hash.wrapping_add(stream.len as u64));
    }
    let started = Instant::now();
    drop(streams);
    cycle.destruction = started.elapsed().as_secs_f64();
    Ok(cycle)
}

fn main() -> Result<(), String> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 3 {
        return Err("usage: comrak-runner <check|correctness|sample|native> <files.txt> [expected-files.txt|target-ms]".into());
    }
    let (documents, total) = load_documents(&args[2])?;
    if documents.is_empty() { return Err("empty corpus list".into()); }
    match args[1].as_str() {
        "html" => {
            let target = args.get(3).and_then(|value| value.parse::<f64>().ok()).unwrap_or(250.0) / 1000.0;
            html_sample(&documents, total, target)?;
        }
        "html-dump" => {
            let (options, mut buffer) = (html_options(), String::new());
            let mut out = std::io::stdout().lock();
            for document in &documents { write_html_record(&mut out, html_document(&mut buffer, &options, &document.text)?)?; }
        }
        "native" => {
            let target = args.get(3).and_then(|value| value.parse::<f64>().ok()).unwrap_or(250.0) / 1000.0;
            native_sample(&documents, total, target)?;
        }
        "correctness" => {
            let (expected, _) = load_documents(args.get(3).ok_or("missing expected-files.txt")?)?;
            let (html_misses, invalid, stream_misses) = stream_correctness(&documents, &expected)?;
            let total = documents.len();
            println!("{{\"implementation\":\"comrak\",\"passed\":{},\"total\":{total},\"invalid\":{invalid},\"identical\":{},\"htmlMisses\":{html_misses:?},\"streamMisses\":{stream_misses:?}}}",
                     total - invalid - html_misses.len(), total - invalid - stream_misses.len());
        }
        "check" => {
            // Full structural validation/rendering plus byte identity on a
            // second parse, outside timing. Differences from cmark remain data.
            for document in &documents {
                let first = stream_document(&document.text)?;
                ck(unsafe { stream_validate(&first) })?;
                let mut html = ptr::null_mut();
                let mut len = 0;
                ck(unsafe { stream_render_html(&first, &mut html, &mut len) })?;
                unsafe { stream_render_free(html) };
                let second = stream_document(&document.text)?;
                if first.bytes() != second.bytes() { return Err("nondeterministic stream".into()); }
            }
            println!("{{\"implementation\":\"comrak\",\"documents\":{},\"bytes\":{},\"ok\":true}}", documents.len(), total);
        }
        "sample" => {
            let target = args.get(3).and_then(|value| value.parse::<f64>().ok()).unwrap_or(250.0) / 1000.0;
            let mut sum = Cycle::default();
            let passes = timed_passes(target, |timed| {
                let cycle = run_cycle(&documents)?;
                let build = cycle.build;
                if timed {
                    sum.traversal += cycle.traversal;
                    sum.destruction += cycle.destruction;
                    sum.retained = cycle.retained;
                    sum.capacity = cycle.capacity;
                    sum.allocations = cycle.allocations;
                    sum.records = cycle.records;
                    sum.checksum = cycle.checksum;
                    sum.stream_checksum = cycle.stream_checksum;
                }
                Ok(build)
            })?;
            println!("{{\"implementation\":\"comrak\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"cleanupSeconds\":0,\"traversalSeconds\":{:.9},\"destructionSeconds\":{:.9},\"retainedBytes\":{},\"capacityBytes\":{},\"peakBytes\":{},\"blockBytes\":{},\"allocations\":{},\"nodes\":{},\"stringBytes\":{},\"checksum\":\"{:016x}\",\"streamChecksum\":\"{:016x}\",\"nativeCapacityBytes\":0}}",
                documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()),
                sum.traversal, sum.destruction, sum.retained, sum.capacity, sum.capacity, sum.capacity,
                sum.allocations, sum.records, sum.retained, sum.checksum, sum.stream_checksum);
        }
        _ => return Err("unknown mode".into()),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn html(source: &str) -> String {
        let stream = stream_document(source).unwrap();
        assert_ne!(unsafe { stream_validate(&stream) }, 0);
        let mut output = ptr::null_mut();
        let mut len = 0;
        assert_ne!(unsafe { stream_render_html(&stream, &mut output, &mut len) }, 0);
        let text = String::from_utf8(unsafe { std::slice::from_raw_parts(output, len) }.to_vec()).unwrap();
        unsafe { stream_render_free(output) };
        text
    }

    #[test]
    fn commonmark_profile_disables_extensions() {
        assert_eq!(html("~~deleted~~ www.example.com\n"), "<p>~~deleted~~ www.example.com</p>\n");
        assert_eq!(html("| a |\n| - |\n| b |\n"), "<p>| a |\n| - |\n| b |</p>\n");
    }

    #[test]
    fn public_ast_title_gap_is_not_hidden() {
        let absent = stream_document("[x](url)").unwrap();
        let empty = stream_document("[x](url \"\")").unwrap();
        assert_eq!(absent.bytes(), empty.bytes());
        assert_eq!(html("[x](url \"title\")"), "<p><a href=\"url\" title=\"title\">x</a></p>\n");
    }

    #[test]
    fn ordered_delimiter_matches_reference() {
        let source = "3) item\n";
        let stream = stream_document(source).unwrap();
        let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
        assert_eq!(reference.error, 0);
        assert_eq!(stream.bytes(), reference.stream.bytes());
    }

    #[test]
    fn commonmark_nodes_match_reference() {
        for source in [
            "# heading\n\n> **bold** and *emphasis*\n",
            "- tight\n- list\n\n1. loose\n\n2. list\n",
            "```js extra\na & b\n```\n\n    indented\n",
            "a &amp; b \\* c  \nline\nsoft\n",
            "[reference][r] ![image](img \"title\") <a@example.com>\n\n[r]: /url \"title\"\n",
            "<div>\nraw\n</div>\n\n<span\n class=\"x\">inline</span>\n",
        ] {
            let stream = stream_document(source).unwrap();
            let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
            assert_eq!(reference.error, 0);
            assert_eq!(stream.bytes(), reference.stream.bytes(), "{source}");
        }
    }
}
