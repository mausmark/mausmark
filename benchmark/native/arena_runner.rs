// Shared runner for the two related arena-AST engines. Each entry point supplies
// engine aliases, NAME, and options(); conversion is in arena_stream.rs.
use std::ffi::{c_int, c_uchar, c_uint};
use std::{fs, ptr};
use std::time::Instant;

#[repr(C)]
struct Stream {
    data: *mut c_uchar, len: usize, reserved: usize, overflow: c_int,
    text_at: usize, text_end: usize,
}
#[repr(C)]
struct StreamResult { stream: Stream, error: c_int }
extern "C" {
    fn stream_init(s: *mut Stream, len: usize) -> c_int;
    fn stream_free(s: *mut Stream);
    fn stream_open(s: *mut Stream, kind: c_int) -> c_int;
    fn stream_close(s: *mut Stream) -> c_int;
    fn stream_leaf(s: *mut Stream, kind: c_int) -> c_int;
    fn stream_text(s: *mut Stream, kind: c_int, data: *const u8, len: usize) -> c_int;
    fn stream_text_append(s: *mut Stream, data: *const u8, len: usize) -> c_int;
    fn stream_heading(s: *mut Stream, level: c_int) -> c_int;
    fn stream_list(s: *mut Stream, flags: c_uint, start: u32) -> c_int;
    fn stream_code_block(s: *mut Stream, info: *const u8, info_len: usize,
                         literal: *const u8, literal_len: usize) -> c_int;
    fn stream_link(s: *mut Stream, kind: c_int, flags: c_uint, url: *const u8, url_len: usize,
                   title: *const u8, title_len: usize) -> c_int;
    fn stream_traverse(s: *const Stream, checksum: *mut u64, records: *mut u64) -> c_int;
    fn stream_validate(s: *const Stream) -> c_int;
    fn stream_render_html(s: *const Stream, html: *mut *mut u8, len: *mut usize) -> c_int;
    fn stream_render_free(html: *mut u8);
    fn stream_from_cmark(source: *const u8, len: usize) -> StreamResult;
}
fn ck(ok: c_int) -> Result<(), String> {
    if ok == 0 { Err("stream operation failed".into()) } else { Ok(()) }
}
impl Stream {
    fn new(len: usize) -> Result<Self, String> {
        let mut s = Self { data: ptr::null_mut(), len: 0, reserved: 0, overflow: 0, text_at: 0, text_end: 0 };
        ck(unsafe { stream_init(&mut s, len) })?;
        Ok(s)
    }
    fn bytes(&self) -> &[u8] { unsafe { std::slice::from_raw_parts(self.data, self.len) } }
    fn html(&self) -> Result<Vec<u8>, String> {
        ck(unsafe { stream_validate(self) })?;
        let mut data = ptr::null_mut();
        let mut len = 0;
        ck(unsafe { stream_render_html(self, &mut data, &mut len) })?;
        let result = unsafe { std::slice::from_raw_parts(data, len) }.to_vec();
        unsafe { stream_render_free(data) };
        Ok(result)
    }
}
impl Drop for Stream { fn drop(&mut self) { unsafe { stream_free(self) }; } }

include!("arena_stream.rs");
include!("timing.rs");

// One arena per process, sized by the engine's own heuristic for the largest
// document and reset between documents: the same reused-capacity policy as
// Mausmark's arena, and the reuse both allocators document. A fresh
// Allocator::new() per document would instead pay bumpalo's chunk growth on
// every parse, which neither engine recommends.
fn arena_for(docs: &[String]) -> Allocator {
    Allocator::with_capacity(Allocator::capacity_for_source_len(docs.iter().map(String::len).max().unwrap_or(0)))
}
fn stream_document(arena: &mut Allocator, source: &str) -> Result<Stream, String> {
    let mut stream = Stream::new(source.len())?;
    {
        let doc = Parser::with_options(arena, source, options()).parse().map_err(|e| e.to_string())?;
        ck(unsafe { stream_open(&mut stream, 1) })?;
        emit_nodes(&mut stream, &doc.children, false)?;
        ck(unsafe { stream_close(&mut stream) })?;
    }
    // The reset is the arena's teardown and stays inside the headline.
    arena.reset();
    Ok(stream)
}
// Source to HTML through the engine's own renderer, reused across documents so
// its output buffer stays warm; the arena reset stays inside the timing.
fn html_document<'r>(arena: &mut Allocator, renderer: &'r mut HtmlRenderer, source: &str) -> Result<&'r str, String> {
    let html = {
        let doc = Parser::with_options(arena, source, options()).parse().map_err(|e| e.to_string())?;
        render_html(renderer, &doc)
    };
    arena.reset();
    Ok(html)
}
// The same producer with phase timers, for the separate `components` pass, like
// the C runner's diagnostic producers: parse into the engine's AST, convert it
// to stream records, and reset the arena. Stream allocation is in neither phase.
fn stream_document_split(arena: &mut Allocator, source: &str, phases: &mut [f64; 3]) -> Result<Stream, String> {
    let mut stream = Stream::new(source.len())?;
    {
        let started = Instant::now();
        let doc = Parser::with_options(arena, source, options()).parse().map_err(|e| e.to_string())?;
        let parsed = Instant::now();
        phases[0] += (parsed - started).as_secs_f64();
        ck(unsafe { stream_open(&mut stream, 1) })?;
        emit_nodes(&mut stream, &doc.children, false)?;
        ck(unsafe { stream_close(&mut stream) })?;
        phases[1] += parsed.elapsed().as_secs_f64();
    }
    let started = Instant::now();
    arena.reset();
    phases[2] += started.elapsed().as_secs_f64();
    Ok(stream)
}
fn mix(hash: u64, value: u64) -> u64 {
    hash ^ value.wrapping_add(0x9e3779b97f4a7c15).wrapping_add(hash << 6).wrapping_add(hash >> 2)
}
fn load(list: &str) -> Result<Vec<String>, String> {
    fs::read_to_string(list).map_err(|e| e.to_string())?.lines().filter(|p| !p.is_empty())
        .map(|p| fs::read_to_string(p).map_err(|e| format!("{p}: {e}"))).collect()
}
#[derive(Default)]
struct Cycle {
    build: f64, traversal: f64, destruction: f64,
    retained: usize, capacity: usize, records: u64, checksum: u64, stream_checksum: u64,
}
fn cycle(arena: &mut Allocator, docs: &[String]) -> Result<Cycle, String> {
    let mut result = Cycle::default();
    let start = Instant::now();
    let streams: Vec<_> = docs.iter().map(|s| stream_document(arena, s)).collect::<Result<_, _>>()?;
    result.build = start.elapsed().as_secs_f64();
    let start = Instant::now();
    for stream in &streams {
        let (mut hash, mut records) = (0, 0);
        ck(unsafe { stream_traverse(stream, &mut hash, &mut records) })?;
        result.records += records;
        result.checksum = mix(result.checksum, hash);
    }
    result.traversal = start.elapsed().as_secs_f64();
    for stream in &streams {
        result.retained += stream.len;
        result.capacity += stream.reserved;
        let hash = stream.bytes().iter().fold(1469598103934665603u64, |h, b| h.wrapping_mul(1099511628211) ^ *b as u64);
        result.stream_checksum = mix(result.stream_checksum, hash.wrapping_add(stream.len as u64));
    }
    let start = Instant::now();
    drop(streams);
    result.destruction = start.elapsed().as_secs_f64();
    Ok(result)
}
fn native_once(arena: &mut Allocator, docs: &[String]) -> Result<(f64, u64, u64), String> {
    let (mut seconds, mut count, mut checksum) = (0.0, 0, 0);
    for source in docs {
        let opts = options();
        {
            let start = Instant::now();
            let doc = Parser::with_options(arena, source, opts).parse().map_err(|e| e.to_string())?;
            seconds += start.elapsed().as_secs_f64();
            // Observe the retained AST outside timing without rendering or adapting.
            std::hint::black_box(&doc);
            count += doc.children.len() as u64;
            checksum = mix(checksum, doc.children.len() as u64);
        }
        // Like Mausmark's native row, the arena's reset stays outside the timer.
        arena.reset();
    }
    Ok((seconds, count, checksum))
}
fn main() -> Result<(), String> {
    let args: Vec<_> = std::env::args().collect();
    let docs = load(args.get(2).ok_or("expected mode and files.txt")?)?;
    if docs.is_empty() { return Err("empty corpus".into()); }
    let total: usize = docs.iter().map(String::len).sum();
    let target = args.get(3).and_then(|s| s.parse::<f64>().ok()).unwrap_or(250.0) / 1000.0;
    let mut arena = arena_for(&docs);
    let arena = &mut arena;
    match args[1].as_str() {
        "correctness" => {
            let expected = load(args.get(3).ok_or("expected HTML list")?)?;
            if docs.len() != expected.len() { return Err("correctness lists differ".into()); }
            let (mut html_misses, mut invalid, mut stream_misses) = (Vec::new(), 0, Vec::new());
            for (i, (source, expected)) in docs.iter().zip(&expected).enumerate() {
                let stream = match stream_document(arena, source) { Ok(s) => s, Err(e) => {
                    eprintln!("example {}: {e}", i + 1); invalid += 1; continue;
                }};
                let html = match stream.html() { Ok(h) => h, Err(_) => { invalid += 1; continue; }};
                if html != expected.as_bytes() { html_misses.push(i + 1); }
                if html != expected.as_bytes() && std::env::var_os("MAUSMARK_BENCH_FAILURES").is_some() {
                    eprintln!("example {} expected: {:?}\nactual: {:?}", i + 1, expected, String::from_utf8_lossy(&html));
                }
                let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
                if reference.error != 0 { return Err(format!("cmark reference failed: example {}", i + 1)); }
                if stream.bytes() != reference.stream.bytes() { stream_misses.push(i + 1); }
            }
            let total = docs.len();
            println!("{{\"implementation\":\"{NAME}\",\"passed\":{},\"total\":{total},\"invalid\":{invalid},\"identical\":{},\"htmlMisses\":{html_misses:?},\"streamMisses\":{stream_misses:?}}}",
                     total - invalid - html_misses.len(), total - invalid - stream_misses.len());
        }
        "check" => {
            for source in &docs {
                let stream = stream_document(arena, source)?;
                stream.html()?;
                if stream.bytes() != stream_document(arena, source)?.bytes() { return Err("nondeterministic stream".into()); }
            }
            println!("{{\"implementation\":\"{NAME}\",\"documents\":{},\"bytes\":{total},\"ok\":true}}", docs.len());
        }
        "sample" => {
            let (mut traversal, mut destruction) = (0.0, 0.0);
            let mut last = None;
            let passes = timed_passes(target, |timed| {
                let c = cycle(arena, &docs)?;
                let build = c.build;
                if timed { traversal += c.traversal; destruction += c.destruction; last = Some(c); }
                Ok(build)
            })?;
            let last = last.ok_or("no timed pass")?;
            println!("{{\"implementation\":\"{NAME}\",\"documents\":{},\"bytes\":{total},\"iterations\":{},{},\"traversalSeconds\":{traversal:.9},\"destructionSeconds\":{destruction:.9},\"retainedBytes\":{},\"capacityBytes\":{},\"allocations\":{},\"nodes\":{},\"checksum\":\"{:016x}\",\"streamChecksum\":\"{:016x}\"}}",
                docs.len(), passes.iterations, throughput_json(&passes, total, docs.len()),
                last.retained, last.capacity, docs.len(), last.records, last.checksum, last.stream_checksum);
        }
        "components" => {
            let (mut phases, mut instrumented) = ([0.0; 3], 0.0);
            let passes = timed_passes(target, |timed| {
                let mut pass = [0.0; 3];
                let start = Instant::now();
                let streams: Vec<_> = docs.iter().map(|s| stream_document_split(arena, s, &mut pass)).collect::<Result<_, _>>()?;
                let build = start.elapsed().as_secs_f64();
                drop(streams);
                if timed {
                    for (sum, value) in phases.iter_mut().zip(pass) { *sum += value; }
                    instrumented += build;
                }
                Ok(build)
            })?;
            println!("{{\"implementation\":\"{NAME}\",\"iterations\":{},\"instrumentedSeconds\":{instrumented:.9},\"nativeSeconds\":{:.9},\"conversionSeconds\":{:.9},\"nativeRecords\":0,\"nativeChecksum\":\"0\",\"nativePayloadBytes\":0,\"teardownSeconds\":{:.9}}}",
                passes.iterations, phases[0], phases[1], phases[2]);
        }
        "native" => {
            let (mut records, mut checksum) = (0, 0);
            let passes = timed_passes(target, |timed| {
                let s = native_once(arena, &docs)?;
                if timed { records = s.1; checksum = mix(checksum, s.2); }
                Ok(s.0)
            })?;
            println!("{{\"implementation\":\"{NAME}\",\"documents\":{},\"bytes\":{total},\"iterations\":{},{},\"nativeRecords\":{records},\"nativeChecksum\":\"{checksum:016x}\",\"nativePayloadBytes\":0}}",
                docs.len(), passes.iterations, throughput_json(&passes, total, docs.len()));
        }
        "html" => {
            let mut renderer = html_renderer();
            let mut html_bytes = 0;
            let passes = timed_passes(target, |_| {
                // One timer per batch, like every runner's HTML mode.
                let start = Instant::now();
                let mut bytes = 0;
                for source in &docs { bytes += html_document(arena, &mut renderer, source)?.len(); }
                let seconds = start.elapsed().as_secs_f64();
                html_bytes = bytes;
                Ok(seconds)
            })?;
            println!("{{\"implementation\":\"{NAME}\",\"documents\":{},\"bytes\":{total},\"iterations\":{},{},\"htmlBytes\":{html_bytes}}}",
                docs.len(), passes.iterations, throughput_json(&passes, total, docs.len()));
        }
        "html-dump" => {
            let mut renderer = html_renderer();
            let mut out = std::io::stdout().lock();
            for source in &docs { write_html_record(&mut out, html_document(arena, &mut renderer, source)?)?; }
        }
        _ => return Err("expected check, correctness, sample, native, html, or html-dump".into()),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn doc(source: &str) -> Stream {
        stream_document(&mut Allocator::new(), source).unwrap()
    }

    fn html(source: &str) -> String {
        String::from_utf8(doc(source).html().unwrap()).unwrap()
    }

    #[test]
    fn commonmark_profile_disables_extensions() {
        assert_eq!(html("~~deleted~~ www.example.com\n"), "<p>~~deleted~~ www.example.com</p>\n");
        assert_eq!(html("| a |\n| - |\n| b |\n"), "<p>| a |\n| - |\n| b |</p>\n");
        assert_eq!(html("---\ntitle: metadata\n---\n"), "<hr />\n<h2>title: metadata</h2>\n");
    }

    #[test]
    fn titles_preserve_absent_versus_empty() {
        assert_ne!(doc("[x](url)").bytes(), doc("[x](url \"\")").bytes());
        assert_eq!(html("[x](url \"\")"), "<p><a href=\"url\" title=\"\">x</a></p>\n");
    }

    #[test]
    fn commonmark_stream_matches_reference() {
        for source in [
            "# heading\n\n> **bold** and *emphasis*\n",
            "- tight\n- list\n\n1. loose\n\n2. list\n",
            "```js extra\na & b\n```\n\n    indented\n",
            "a &amp; b \\* c  \nline\nsoft\n",
            "[reference][r] ![image](img \"title\") <a@example.com>\n\n[r]: /url \"title\"\n",
            "<div>\nraw\n</div>\n\n<span\nclass=\"x\">inline</span>\n",
        ] {
            let stream = doc(source);
            let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
            assert_eq!(reference.error, 0);
            assert_eq!(stream.bytes(), reference.stream.bytes(), "{source}");
        }
    }

    #[test]
    fn list_delimiter_gap_is_reported_not_reparsed() {
        let source = "3) item\n";
        let stream = doc(source);
        let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
        assert_eq!(reference.error, 0);
        assert_ne!(stream.bytes(), reference.stream.bytes());
        assert_eq!(stream.html().unwrap(), reference.stream.html().unwrap());
    }

    #[test]
    fn nested_image_alt_is_renderable() {
        assert_eq!(html("![*a* **b** `c`](img)"), "<p><img src=\"img\" alt=\"a b c\" /></p>\n");
        if NAME == "ferromark" {
            let source = "![*a* **b** `c`](img)";
            let stream = doc(source);
            let reference = unsafe { stream_from_cmark(source.as_ptr(), source.len()) };
            assert_eq!(stream.bytes(), reference.stream.bytes());
        }
    }
}
