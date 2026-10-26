// Included only in a source snapshot before scan_inline's definition.
#include <stdio.h>
#include <stdlib.h>
static u32 exp_trace_doc;
static void exp_trace(String input, isize p, isize j, isize hi, u8 ch, u8 cm) {
    struct { u32 before, after, span, marker, align, cm, length, doc; u8 bytes[96]; } e = {0};
    _Static_assert(sizeof(e) == 128, "trace stride");
    u8 prev = p > 0 ? input.data[p-1] : 0, next = j < input.len ? input.data[j] : 0;
    e.before = cm && prev >= 128 ? cm_flank_before(input, p) : prev;
    e.after = cm && next >= 128 ? cm_flank_after(input, j) : next;
    e.span = (u32)(hi - p < 64 ? hi - p : 64);
    e.marker = ch; e.align = (u32)((usize)(input.data + p) & 31);
    e.cm = cm; e.length = (u32)(j-p); e.doc = exp_trace_doc;
    assert(e.length <= e.span);
    mem_copy(e.bytes + e.align, input.data + p, e.span);
    static FILE *out;
    if (!out) { out = fopen(getenv("INLINE_TRACE"), "wb"); assert(out); }
    assert(fwrite(&e, sizeof(e), 1, out) == 1);
}
