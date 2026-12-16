use pulldown_cmark::{html::push_html, CodeBlockKind, Event, LinkType, Options, Parser, Tag, TagEnd};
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
    fn stream_heading(stream: *mut Stream, level: c_int) -> c_int;
    fn stream_list(stream: *mut Stream, flags: c_uint, start: u32) -> c_int;
    fn stream_code_block(stream: *mut Stream, info: *const c_uchar, info_len: usize,
                         literal: *const c_uchar, literal_len: usize) -> c_int;
    fn stream_link(stream: *mut Stream, kind: c_int, flags: c_uint, url: *const c_uchar, url_len: usize,
                   title: *const c_uchar, title_len: usize) -> c_int;
    fn stream_text_append(stream: *mut Stream, data: *const c_uchar, len: usize) -> c_int;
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
const S_LINK_HAS_URL: c_uint = 1;
const S_LINK_HAS_TITLE: c_uint = 2;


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

fn native_once(documents: &[Document]) -> Result<(f64, u64, u64), String> {
    let started = Instant::now();
    let mut records = 0u64;
    let mut checksum = 1469598103934665603u64;
    for document in documents {
        let parser = Parser::new_ext(&document.text, Options::empty());
        // Consume each event without reading its text bytes: the floor is the
        // cost of producing events, and the other native rows keep hashing
        // out of their timers too.
        for event in parser {
            records += 1;
            let (kind, len): (u64, usize) = match &event {
                Event::Start(_) => (1, 0),
                Event::End(_) => (2, 0),
                Event::Text(value) => (3, value.len()),
                Event::Code(value) => (4, value.len()),
                Event::Html(value) => (5, value.len()),
                Event::InlineHtml(value) => (6, value.len()),
                Event::SoftBreak => (7, 0),
                Event::HardBreak => (8, 0),
                Event::Rule => (9, 0),
                _ => (10, 0),
            };
            checksum = checksum.wrapping_mul(1099511628211) ^ kind ^ len as u64;
            std::hint::black_box(&event);
        }
    }
    Ok((started.elapsed().as_secs_f64(), records, checksum))
}

// pulldown's own HTML writer into one String reused across documents.
fn html_document<'o>(out: &'o mut String, source: &str) -> &'o str {
    out.clear();
    push_html(out, Parser::new_ext(source, Options::empty()));
    out
}

fn html_sample(documents: &[Document], total: usize, target: f64) -> Result<(), String> {
    let mut out = String::new();
    let mut html_bytes = 0;
    let passes = timed_passes(target, |_| {
        let started = Instant::now();
        let mut bytes = 0;
        for document in documents { bytes += html_document(&mut out, &document.text).len(); }
        let seconds = started.elapsed().as_secs_f64();
        html_bytes = bytes;
        Ok(seconds)
    })?;
    println!("{{\"implementation\":\"pulldown-cmark\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"htmlBytes\":{}}}",
        documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()), html_bytes);
    Ok(())
}

fn native_sample(documents: &[Document], total: usize, target: f64) -> Result<(), String> {
    let (mut records, mut checksum) = (0, 0u64);
    let passes = timed_passes(target, |timed| {
        let sample = native_once(documents)?;
        if timed {
            records = sample.1;
            checksum ^= sample.2.wrapping_add(0x9e3779b97f4a7c15).wrapping_add(checksum << 6).wrapping_add(checksum >> 2);
        }
        Ok(sample.0)
    })?;
    println!("{{\"implementation\":\"pulldown-cmark\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"nativeRecords\":{},\"nativeChecksum\":\"{:016x}\",\"nativePayloadBytes\":0}}",
        documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()), records, checksum);
    Ok(())
}

// =============================================================================
// Stream producer. pulldown's events are already enter/exit pairs, so the frame
// stack carries only what streaming cannot: the parts of a record that must be
// written in one piece (a code block's info with its literal), the paragraph
// cmark keeps inside a tight list item, and the offset of a list's flags byte,
// because tightness is only disproved later by a paragraph inside an item.
//
// pulldown's public events do not carry a list's ')' vs '.' delimiter, so that
// flag is never set here. It shows up as an `identical` miss, not an HTML one.
// =============================================================================

fn ck(ok: c_int) -> Result<(), String> {
    if ok == 0 {
        Err("stream write failed".into())
    } else {
        Ok(())
    }
}

enum StreamFrameKind {
    Container,
    Code(Vec<u8>, Vec<u8>),
    Html(Vec<u8>),
}

struct StreamFrame {
    end: TagEnd,
    kind: StreamFrameKind,
    item: bool,
    paragraph_open: bool,
    list_flags_at: Option<usize>,
}

fn stream_ensure_paragraph(stream: &mut Stream, frames: &mut [StreamFrame]) -> Result<(), String> {
    if let Some(top) = frames.last_mut() {
        if top.item && !top.paragraph_open {
            ck(unsafe { stream_open(stream, S_PARAGRAPH) })?;
            top.paragraph_open = true;
        }
    }
    Ok(())
}

fn stream_close_paragraph(stream: &mut Stream, frames: &mut [StreamFrame]) -> Result<(), String> {
    if let Some(top) = frames.last_mut() {
        if top.paragraph_open {
            top.paragraph_open = false;
            ck(unsafe { stream_close(stream) })?;
        }
    }
    Ok(())
}

// A paragraph inside an item means the enclosing list is loose. The LIST record
// is already written, so the flags byte is patched in place.
fn stream_mark_loose(stream: &Stream, frames: &[StreamFrame]) {
    for frame in frames.iter().rev() {
        if let Some(at) = frame.list_flags_at {
            unsafe { *stream.data.add(at) &= !(S_LIST_TIGHT as u8) };
            return;
        }
    }
}

fn stream_events(stream: &mut Stream, source: &str) -> Result<(), String> {
    ck(unsafe { stream_open(stream, S_DOCUMENT) })?;
    let mut frames: Vec<StreamFrame> = Vec::new();
    for event in Parser::new_ext(source, Options::empty()) {
        match event {
            Event::Start(tag) => {
                let end = tag.to_end();
                let inline = matches!(
                    &tag,
                    Tag::Emphasis | Tag::Strong | Tag::Link { .. } | Tag::Image { .. }
                );
                if inline {
                    stream_ensure_paragraph(stream, &mut frames)?;
                } else {
                    stream_close_paragraph(stream, &mut frames)?;
                }
                let mut kind = StreamFrameKind::Container;
                let mut item = false;
                let mut list_flags_at = None;
                match tag {
                    Tag::Paragraph => {
                        if frames.last().is_some_and(|frame| frame.item) {
                            stream_mark_loose(stream, &frames);
                        }
                        ck(unsafe { stream_open(stream, S_PARAGRAPH) })?;
                    }
                    Tag::Heading { level, .. } => {
                        ck(unsafe { stream_heading(stream, level as c_int) })?;
                    }
                    Tag::BlockQuote(None) => ck(unsafe { stream_open(stream, S_BLOCK_QUOTE) })?,
                    Tag::CodeBlock(block_kind) => {
                        let info = match block_kind {
                            CodeBlockKind::Fenced(info) => info.as_bytes().to_vec(),
                            CodeBlockKind::Indented => Vec::new(),
                        };
                        kind = StreamFrameKind::Code(info, Vec::new());
                    }
                    Tag::HtmlBlock => kind = StreamFrameKind::Html(Vec::new()),
                    Tag::List(start) => {
                        let ordered = start.is_some();
                        let mut flags = S_LIST_TIGHT;
                        if ordered {
                            flags |= S_LIST_ORDERED;
                        }
                        list_flags_at = Some(stream.len + 1);
                        let first = start.unwrap_or(0).min(u32::MAX as u64) as u32;
                        ck(unsafe { stream_list(stream, flags, if ordered { first } else { 0 }) })?;
                    }
                    Tag::Item => {
                        item = true;
                        ck(unsafe { stream_open(stream, S_ITEM) })?;
                    }
                    Tag::Emphasis => ck(unsafe { stream_open(stream, S_EMPH) })?,
                    Tag::Strong => ck(unsafe { stream_open(stream, S_STRONG) })?,
                    Tag::Link {
                        link_type,
                        dest_url,
                        title,
                        ..
                    }
                    | Tag::Image {
                        link_type,
                        dest_url,
                        title,
                        ..
                    } => {
                        let image = matches!(end, TagEnd::Image);
                        let mut prefixed = Vec::new();
                        let url: &[u8] = if link_type == LinkType::Email {
                            prefixed.reserve_exact(7 + dest_url.len());
                            prefixed.extend_from_slice(b"mailto:");
                            prefixed.extend_from_slice(dest_url.as_bytes());
                            &prefixed
                        } else {
                            dest_url.as_bytes()
                        };
                        // pulldown reports an absent title as an empty one, so a
                        // non-empty title is the only one reportable as present.
                        let flags = S_LINK_HAS_URL
                            | if title.is_empty() { 0 } else { S_LINK_HAS_TITLE };
                        ck(unsafe {
                            stream_link(
                                stream,
                                if image { S_IMAGE } else { S_LINK },
                                flags,
                                url.as_ptr(),
                                url.len(),
                                title.as_bytes().as_ptr(),
                                title.len(),
                            )
                        })?;
                    }
                    _ => return Err("extension event in CommonMark profile".into()),
                }
                frames.push(StreamFrame {
                    end,
                    kind,
                    item,
                    paragraph_open: false,
                    list_flags_at,
                });
            }
            Event::End(end) => {
                stream_close_paragraph(stream, &mut frames)?;
                let frame = frames.pop().ok_or("unbalanced end event")?;
                if frame.end != end {
                    return Err("mismatched end event".into());
                }
                match frame.kind {
                    StreamFrameKind::Code(info, literal) => ck(unsafe {
                        stream_code_block(
                            stream,
                            info.as_ptr(),
                            info.len(),
                            literal.as_ptr(),
                            literal.len(),
                        )
                    })?,
                    StreamFrameKind::Html(literal) => ck(unsafe {
                        stream_text(stream, S_HTML_BLOCK, literal.as_ptr(), literal.len())
                    })?,
                    StreamFrameKind::Container => ck(unsafe { stream_close(stream) })?,
                }
            }
            Event::Text(text) => match frames.last_mut().map(|frame| &mut frame.kind) {
                Some(StreamFrameKind::Code(_, bytes)) | Some(StreamFrameKind::Html(bytes)) => {
                    bytes.extend_from_slice(text.as_bytes())
                }
                _ => {
                    stream_ensure_paragraph(stream, &mut frames)?;
                    ck(unsafe {
                        stream_text_append(stream, text.as_bytes().as_ptr(), text.len())
                    })?;
                }
            },
            Event::Code(text) => {
                stream_ensure_paragraph(stream, &mut frames)?;
                ck(unsafe { stream_text(stream, S_CODE, text.as_bytes().as_ptr(), text.len()) })?;
            }
            Event::Html(html) => match frames.last_mut().map(|frame| &mut frame.kind) {
                Some(StreamFrameKind::Html(bytes)) => bytes.extend_from_slice(html.as_bytes()),
                _ => {
                    stream_ensure_paragraph(stream, &mut frames)?;
                    ck(unsafe {
                        stream_text(stream, S_HTML_INLINE, html.as_bytes().as_ptr(), html.len())
                    })?;
                }
            },
            Event::InlineHtml(html) => {
                stream_ensure_paragraph(stream, &mut frames)?;
                ck(unsafe {
                    stream_text(stream, S_HTML_INLINE, html.as_bytes().as_ptr(), html.len())
                })?;
            }
            Event::SoftBreak => {
                stream_ensure_paragraph(stream, &mut frames)?;
                ck(unsafe { stream_leaf(stream, S_SOFTBREAK) })?;
            }
            Event::HardBreak => {
                stream_ensure_paragraph(stream, &mut frames)?;
                ck(unsafe { stream_leaf(stream, S_LINEBREAK) })?;
            }
            Event::Rule => {
                stream_close_paragraph(stream, &mut frames)?;
                ck(unsafe { stream_leaf(stream, S_THEMATIC_BREAK) })?;
            }
            _ => return Err("extension event in CommonMark profile".into()),
        }
    }
    if !frames.is_empty() {
        return Err("unclosed pulldown events".into());
    }
    ck(unsafe { stream_close(stream) })
}

fn stream_document(source: &str) -> Result<Stream, String> {
    let mut stream = Stream {
        data: ptr::null_mut(),
        len: 0,
        reserved: 0,
        overflow: 0,
        text_at: 0,
        text_end: 0,
    };
    if unsafe { stream_init(&mut stream, source.len()) } == 0 {
        return Err("stream allocation failed".into());
    }
    match stream_events(&mut stream, source) {
        Ok(()) => Ok(stream),
        Err(error) => {
            unsafe { stream_free(&mut stream) };
            Err(error)
        }
    }
}

// Mirrors the C runner's stream-correctness: HTML rendered from this
// implementation's own buffer against the reference, plus whether the buffer is
// byte-identical to cmark's.
fn stream_correctness(markdown: &[Document], expected: &[Document]) -> Result<(Vec<usize>, usize, Vec<usize>), String> {
    if markdown.len() != expected.len() {
        return Err("correctness lists differ in length".into());
    }
    let (mut html_misses, mut invalid, mut stream_misses) = (Vec::new(), 0, Vec::new());
    for (index, (source, wanted)) in markdown.iter().zip(expected).enumerate() {
        let mut stream = match stream_document(&source.text) {
            Ok(stream) => stream,
            Err(_) => {
                invalid += 1;
                continue;
            }
        };
        if unsafe { stream_validate(&stream) } == 0 {
            invalid += 1;
            unsafe { stream_free(&mut stream) };
            continue;
        }
        let mut html: *mut c_uchar = ptr::null_mut();
        let mut html_len = 0usize;
        if unsafe { stream_render_html(&stream, &mut html, &mut html_len) } == 0 {
            invalid += 1;
            unsafe { stream_free(&mut stream) };
            continue;
        }
        let rendered = unsafe { std::slice::from_raw_parts(html, html_len) };
        let matches = rendered == wanted.text.as_bytes();
        if !matches { html_misses.push(index + 1); }
        if !matches && std::env::var_os("MAUSMARK_BENCH_FAILURES").is_some() {
            eprintln!("stream mismatch: example {}", index + 1);
        }
        unsafe { stream_render_free(html) };
        let mut reference =
            unsafe { stream_from_cmark(source.text.as_ptr(), source.text.len()) };
        if reference.error != 0 {
            unsafe { stream_free(&mut reference.stream); stream_free(&mut stream); }
            return Err(format!("cmark reference failed: example {}", index + 1));
        }
        if reference.stream.len != stream.len ||
            unsafe { std::slice::from_raw_parts(stream.data, stream.len) !=
                     std::slice::from_raw_parts(reference.stream.data, reference.stream.len) } {
            stream_misses.push(index + 1);
        }
        unsafe { stream_free(&mut reference.stream) };
        unsafe { stream_free(&mut stream) };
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

// Every document's stream is held at once, then released together: the
// deliverable is retained, so the reported footprint is the real one and not one
// buffer recycled `count` times.
fn run_cycle(documents: &[Document]) -> Result<Cycle, String> {
    let mut cycle = Cycle::default();
    let started = Instant::now();
    let mut streams = Vec::with_capacity(documents.len());
    for document in documents {
        streams.push(stream_document(&document.text)?);
    }
    cycle.build = started.elapsed().as_secs_f64();
    for stream in &streams {
        cycle.retained += stream.len;
        cycle.capacity += stream.reserved;
        cycle.allocations += 1;
    }

    // Through the same C walker the other implementations use, so the record
    // count and the traversal cost are the same measurement, not a byte hash.
    let started = Instant::now();
    for stream in &streams {
        let mut checksum = 0u64;
        let mut records = 0u64;
        if unsafe { stream_traverse(stream, &mut checksum, &mut records) } == 0 {
            return Err("malformed stream".into());
        }
        cycle.records += records;
        cycle.checksum ^= checksum
            .wrapping_add(0x9e3779b97f4a7c15)
            .wrapping_add(cycle.checksum << 6)
            .wrapping_add(cycle.checksum >> 2);
    }
    cycle.traversal = started.elapsed().as_secs_f64();

    // Buffer identity for the agreement marker. No renderer in the timed loop.
    for stream in &streams {
        let bytes = unsafe { std::slice::from_raw_parts(stream.data, stream.len) };
        let mut hash = 1469598103934665603u64;
        for byte in bytes {
            hash = hash.wrapping_mul(1099511628211) ^ *byte as u64;
        }
        cycle.stream_checksum ^= hash
            .wrapping_add(stream.len as u64)
            .wrapping_add(0x9e3779b97f4a7c15)
            .wrapping_add(cycle.stream_checksum << 6)
            .wrapping_add(cycle.stream_checksum >> 2);
    }

    let started = Instant::now();
    for stream in &mut streams {
        unsafe { stream_free(stream) };
    }
    cycle.destruction = started.elapsed().as_secs_f64();
    Ok(cycle)
}

fn main() -> Result<(), String> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 3 {
        return Err("usage: pulldown-runner <check|correctness|sample|native> <files.txt> [expected-files.txt|target-ms]".into());
    }
    let (documents, total) = load_documents(&args[2])?;
    if args[1] == "native" {
        let target = args
            .get(3)
            .and_then(|value| value.parse::<f64>().ok())
            .unwrap_or(250.0)
            / 1000.0;
        native_sample(&documents, total, target)?;
    } else if args[1] == "html" {
        let target = args.get(3).and_then(|value| value.parse::<f64>().ok()).unwrap_or(250.0) / 1000.0;
        html_sample(&documents, total, target)?;
    } else if args[1] == "html-dump" {
        let mut buffer = String::new();
        let mut out = std::io::stdout().lock();
        for document in &documents { write_html_record(&mut out, html_document(&mut buffer, &document.text))?; }
    } else if args[1] == "correctness" {
        let expected_path = args.get(3).ok_or("missing expected-files.txt")?;
        let (expected, _) = load_documents(expected_path)?;
        let (html_misses, invalid, stream_misses) = stream_correctness(&documents, &expected)?;
        let total = documents.len();
        println!("{{\"implementation\":\"pulldown-cmark\",\"passed\":{},\"total\":{total},\"invalid\":{invalid},\"identical\":{},\"htmlMisses\":{html_misses:?},\"streamMisses\":{stream_misses:?}}}",
                 total - invalid - html_misses.len(), total - invalid - stream_misses.len());
    } else if args[1] == "check" {
        let mut prior = None;
        for _ in 0..2 {
            let cycle = run_cycle(&documents)?;
            if let Some(value) = prior {
                if value != cycle.checksum {
                    return Err("nondeterministic stream".into());
                }
            }
            prior = Some(cycle.checksum);
        }
        println!(
            "{{\"implementation\":\"pulldown-cmark\",\"documents\":{},\"bytes\":{},\"ok\":true}}",
            documents.len(),
            total
        );
    } else if args[1] == "sample" {
        let target = args
            .get(3)
            .and_then(|value| value.parse::<f64>().ok())
            .unwrap_or(250.0)
            / 1000.0;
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
        println!("{{\"implementation\":\"pulldown-cmark\",\"documents\":{},\"bytes\":{},\"iterations\":{},{},\"cleanupSeconds\":0,\"traversalSeconds\":{:.9},\"destructionSeconds\":{:.9},\"retainedBytes\":{},\"capacityBytes\":{},\"peakBytes\":{},\"blockBytes\":{},\"allocations\":{},\"nodes\":{},\"stringBytes\":{},\"checksum\":\"{:016x}\",\"streamChecksum\":\"{:016x}\",\"nativeCapacityBytes\":0}}",
            documents.len(), total, passes.iterations, throughput_json(&passes, total, documents.len()),
            sum.traversal, sum.destruction, sum.retained, sum.capacity, sum.capacity, sum.capacity,
            sum.allocations, sum.records, sum.retained, sum.checksum, sum.stream_checksum);
    } else {
        return Err("unknown mode".into());
    }
    Ok(())
}
