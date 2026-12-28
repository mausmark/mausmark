#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "mausmark_bridge.h"
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"

struct MB_Document { unsigned char *bytes; void *arena; size_t arena_size; MmDoc *doc; LinkRef *refs; int failed; };

static MB_Document *parse_document(const uint8_t *bytes, size_t length, MmParseMode dialect) {
    // mm_parse's own input bound; there is no preview-specific size limit.
    if (length > (size_t)INT32_MAX - 64 || (!bytes && length)) return NULL;
    MB_Document *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->bytes = malloc(length ? length : 1);
    d->arena_size = length * 128 + 65536;
    if (d->arena_size < 64 * 1024 * 1024) d->arena_size = 64 * 1024 * 1024;
    d->arena = mmap(NULL, d->arena_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (!d->bytes || d->arena == MAP_FAILED) { if (d->arena == MAP_FAILED) d->arena = NULL; mb_destroy(d); return NULL; }
    if (length) memcpy(d->bytes, bytes, length);
    d->doc = mm_parse((String){d->bytes, (isize)length}, d->arena, (isize)d->arena_size, dialect);
    if (!d->doc) { mb_destroy(d); return NULL; }
    return d;
}

char *mb_format(const uint8_t *bytes, size_t length, size_t *written) {
    if (!written) return NULL;
    *written = 0;
    MB_Document *d = parse_document(bytes, length, MM_DIALECT_MARKDOWN);
    if (!d) return NULL;
    size_t limit = length * 64 + 65536;
    char *out = NULL;
    for (size_t cap = length * 2 + 65536;; cap *= 2) {
        if (cap > limit) cap = limit;
        out = malloc(cap);
        if (!out) break;
        isize n = mm_render_fmt(d->doc, out, (isize)cap);
        if (n >= 0) { *written = (size_t)n; break; }
        free(out);
        out = NULL;
        if (d->doc->arena->oom || cap == limit) break;
    }
    mb_destroy(d);
    return out;
}

MB_Document *mb_create(const uint8_t *bytes, size_t length) {
    MB_Document *d = parse_document(bytes, length, MM_DIALECT_COMMONMARK);
    if (!d) return NULL;
    d->refs = collect_refs(d->doc, d->doc->arena);
    if (d->doc->arena->oom) { mb_destroy(d); return NULL; }
    return d;
}
void mb_destroy(MB_Document *d) { if (!d) return; if (d->arena) munmap(d->arena, d->arena_size); free(d->bytes); free(d); }
void mb_free(void *p) { free(p); }
int mb_abi_version(void) { return MM_ABI_VERSION; }
size_t mb_count(const MB_Document *d) { return d ? (size_t)d->doc->node_count : 0; }
int mb_failed(const MB_Document *d) { return !d || d->failed || d->doc->arena->oom; }
int mb_type(const MB_Document *d, size_t i) { return i < mb_count(d) ? ND(d->doc, i).type : -1; }
int mb_level(const MB_Document *d, size_t i) { return i < mb_count(d) ? ND(d->doc, i).level : 0; }
int mb_flags(const MB_Document *d, size_t i) { return i < mb_count(d) ? ND(d->doc, i).aux : 0; }
size_t mb_end(const MB_Document *d, size_t i) { return i < mb_count(d) ? (size_t)ND(d->doc, i).skip : mb_count(d); }

// Writes at most s.len * 3 bytes: CommonMark replaces a NUL byte with U+FFFD.
static size_t convert_into(char *out, String s, int decode, int escapes) {
    size_t n = 0;
    for (isize i = 0; i < s.len;) {
        if (escapes && s.data[i] == '\\' && i + 1 < s.len && ((s.data[i + 1] >= 33 && s.data[i + 1] <= 47) || (s.data[i + 1] >= 58 && s.data[i + 1] <= 64) || (s.data[i + 1] >= 91 && s.data[i + 1] <= 96) || (s.data[i + 1] >= 123 && s.data[i + 1] <= 126))) { out[n++] = (char)s.data[i + 1]; i += 2; continue; }
        if (decode && s.data[i] == '&') {
            String r; u8 numeric[4]; isize consumed = cm_entity_decode(s, i, &r, numeric);
            if (consumed) { memcpy(out + n, r.data, (size_t)r.len); n += (size_t)r.len; i += consumed; continue; }
        }
        if (s.data[i] == 0) { out[n++] = (char)0xef; out[n++] = (char)0xbf; out[n++] = (char)0xbd; i++; }
        else out[n++] = (char)s.data[i++];
    }
    return n;
}
static char *convert(String s, int prefix, int decode, int escapes) {
    char *out = malloc((size_t)s.len * 3 + 2); if (!out) return NULL;
    size_t n = 0;
    if (prefix) out[n++] = prefix == MM_JOIN_SPACE ? ' ' : '\n';
    n += convert_into(out + n, s, decode, escapes);
    out[n] = 0; return out;
}
char *mb_text(const MB_Document *d, size_t i, int join, int decode) {
    if (i >= mb_count(d)) return NULL;
    return convert(node_text(d->doc, (isize)i), join ? ND(d->doc, i).level : 0, decode, 0);
}
char *mb_text_run(const MB_Document *d, size_t i, size_t end, int join, int decode, int lines, size_t *next) {
    if (i >= mb_count(d)) return NULL;
    if (end > mb_count(d)) end = mb_count(d);
    MmNode first = ND(d->doc, i);
    if (mm_has_block_range(first.type)) {
        if (next) *next = i + 1;
        return mb_text(d, i, 0, decode);
    }
    size_t j = i + 1, size = (size_t)first.text_len * 3 + 2;
    for (; j < end; j++) {
        MmNode node = ND(d->doc, j);
        if (node.type != first.type) break;
        if (node.level == MM_JOIN_NONE ? node.text_off != ND(d->doc, j - 1).text_off + ND(d->doc, j - 1).text_len : !lines) break;
        size += (size_t)node.text_len * 3 + 1;
    }
    if (next) *next = j;
    char *out = malloc(size); if (!out) return NULL;
    size_t n = 0;
    if (join && first.level != MM_JOIN_NONE) out[n++] = first.level == MM_JOIN_SPACE ? ' ' : '\n';
    // Source-contiguous chunks convert as one slice, so an entity is never split.
    u32 off = first.text_off, len = first.text_len;
    for (size_t k = i + 1; k <= j; k++) {
        MmNode node = k < j ? ND(d->doc, k) : (MmNode){0};
        if (k < j && node.level == MM_JOIN_NONE) { len += node.text_len; continue; }
        n += convert_into(out + n, (String){d->bytes + off, len}, decode, 0);
        if (k == j) break;
        if (lines == MB_LINES_SOFT && node.level == MM_JOIN_NL) {
            // CommonMark strips whitespace before a soft break.
            while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
            out[n++] = ' ';
        } else out[n++] = node.level == MM_JOIN_SPACE ? ' ' : '\n';
        off = node.text_off; len = node.text_len;
    }
    out[n] = 0; return out;
}
size_t mb_content(MB_Document *d, size_t i) {
    if (i >= mb_count(d)) return mb_count(d);
    size_t j = i + 1;
    while (j < mb_end(d, i)) {
        int type = mb_type(d, j);
        if (type != MM_NODE_URL && type != MM_NODE_TITLE && type != MM_NODE_LABEL) break;
        j = mb_end(d, j);
    }
    return j;
}
char *mb_destination(MB_Document *d, size_t i) {
    if (i >= mb_count(d)) return NULL;
    LinkData ld = node_link(d->doc, (isize)i, NULL);
    int level = ND(d->doc, i).level;
    if (mm_ref_needs_lookup(level)) { LinkRef *r = lookup_ref_cm(d->refs, ld.label); if (!r) return NULL; ld.url = r->url; }
    if (!ld.url.data) return NULL;
    char *s = convert(ld.url, 0, 1, 1);
    if (!s) { d->failed = 1; return NULL; }
    if (s && level == MM_REF_AUTOLINK_EMAIL) {
        size_t n = strlen(s); char *p = malloc(n + 8);
        if (p) { memcpy(p, "mailto:", 7); memcpy(p + 7, s, n + 1); }
        free(s); if (!p) d->failed = 1; return p;
    }
    return s;
}

char *mb_title(MB_Document *d, size_t i) {
    if (i >= mb_count(d)) return NULL;
    LinkData ld = node_link(d->doc, (isize)i, NULL);
    if (mm_ref_needs_lookup(ND(d->doc, i).level)) {
        LinkRef *r = lookup_ref_cm(d->refs, ld.label);
        if (!r) return NULL;
        ld.title = r->title;
    }
    if (!ld.title.data) return NULL;
    char *out = malloc((size_t)ld.title.len * 3 + 1);
    if (!out) { d->failed = 1; return NULL; }
    // Match html_escape_title's entity-then-backslash processing, without HTML escaping.
    EntityIter it = {.source = ld.title};
    size_t n = 0;
    for (;;) {
        int c = entity_next(&it);
        if (c < 0) break;
        if (c == '\\') {
            int next = entity_next(&it);
            if (next < 0) { out[n++] = '\\'; break; }
            if (!cm_is_escapee((u8)next)) out[n++] = '\\';
            c = next;
        }
        if (c == 0) { out[n++] = (char)0xef; out[n++] = (char)0xbf; out[n++] = (char)0xbd; }
        else out[n++] = (char)c;
    }
    out[n] = 0;
    return out;
}
