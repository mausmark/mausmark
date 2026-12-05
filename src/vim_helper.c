#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#include "os.h"
#include "os.c"

// Raw channel input: "bufnr changedtick byte_count\n", then exactly byte_count bytes.
static int read_header(i64 fields[3]) {
    for (int i = 0; i < 3; i++) {
        i64 value = 0;
        int digits = 0;
        for (;;) {
            u8 c;
            isize n = os_read(OS_STDIN, &c, 1);
            if (!n && !i && !digits) return 0;
            if (n != 1) return -1;
            if (c == (i == 2 ? '\n' : ' ')) break;
            if (!char_is_digit(c) || ++digits > 19 || value > (INT64_MAX - (c - '0')) / 10)
                return -1;
            value = value * 10 + (c - '0');
        }
        if (!digits) return -1;
        fields[i] = value;
    }
    return 1;
}

static void put_number(Buf *out, i64 number) {
    u8 digits[21];
    buf_write(out, str_from_i64(digits, number));
}

// Index of the last line start at or before offset.
static u32 source_line(const u32 *starts, u32 count, u32 offset) {
    u32 lo = 0, hi = count;
    while (lo + 1 < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid;
        else hi = mid;
    }
    return lo;
}

static u32 put_position(Buf *out, const u32 *starts, u32 count, u32 offset) {
    u32 line = source_line(starts, count, offset);
    put_number(out, line + 1);
    buf_byte(out, ',');
    put_number(out, offset - starts[line] + 1);
    return line;
}

static void put_folds(Buf *out, MmDoc *doc, const u32 *starts, u32 count) {
    u32 open[7] = {0};
    int emitted = 0;
    for (isize i = 1;;) {
        b32 end = i >= doc->node_count;
        MmNode *node = end ? NULL : &doc->nodes[i];
        if (!end && node->type != MM_NODE_HEADING) {
            i = node->skip;
            continue;
        }
        int level = end ? 1 : node->level;
        u32 line = end ? count + 1 : source_line(starts, count, node->text_off) + 1;
        for (int rank = 6; rank >= level; rank--) {
            if (open[rank] && open[rank] + 1 < line) {
                if (emitted++) buf_byte(out, ' ');
                put_number(out, open[rank]);
                buf_byte(out, ',');
                put_number(out, line - 1);
            }
            open[rank] = 0;
        }
        if (end) break;
        open[level] = line;
        i = node->skip;
    }
}

static b32 reply(MmDoc *doc, i64 buffer, i64 tick) {
    u32 count = 1;
    for (isize i = 0; i < doc->len; i++) count += doc->base[i] == '\n';
    isize index_size = (isize)count * (isize)sizeof(u32);
    u32 *starts = os_alloc(index_size);
    if (!starts) return 0;
    starts[0] = 0;
    u32 next = 1;
    for (u32 i = 0; i < doc->len; i++)
        if (doc->base[i] == '\n') starts[next++] = i + 1;

    // At most one highlighting tuple and one fold pair per node.
    isize cap = 128 + doc->node_count * 96;
    Buf out = buf_make(os_alloc(cap), cap);
    if (!out.data) { os_free(starts, index_size); return 0; }
    put_number(&out, buffer);
    buf_byte(&out, ' ');
    put_number(&out, tick);
    buf_byte(&out, '|');
    put_folds(&out, doc, starts, count);
    // Wire order is Vim's property batch order: H1..H6, code, URL.
    for (int group = 1; group <= 8; group++) {
        u8 type = group <= 6 ? MM_NODE_HEADING : group == 7 ? MM_NODE_CODE_BLOCK : MM_NODE_URL;
        buf_byte(&out, '|');
        int emitted = 0;
        for (isize i = 1; i < doc->node_count; i++) {
            MmNode *node = &doc->nodes[i];
            if (node->type != type || (type == MM_NODE_HEADING && node->level != group)) continue;
            u32 start = node->text_off;
            u32 end = type == MM_NODE_URL ? start + node->text_len : node->block_end;
            while (end > start && doc->base[end - 1] == '\n') end--;
            if (end == start) continue;
            if (emitted++) buf_byte(&out, ' ');
            u32 first = put_position(&out, starts, count, start);
            buf_byte(&out, ',');
            u32 last = put_position(&out, starts, count, end);
            // Only marker-style headings can be validated one line at a time.
            if (type == MM_NODE_HEADING && doc->base[start] == '#' && first == last)
                buf_write(&out, S(",1"));
        }
    }
    buf_byte(&out, '\n');
    b32 ok = !out.overflow && os_write(OS_STDOUT, (String){out.data, out.len});
    os_free(out.data, cap);
    os_free(starts, index_size);
    return ok;
}

int main(void) {
    i64 fields[3];
    int status;
    while ((status = read_header(fields)) == 1) {
        if (fields[2] > 64 * 1024 * 1024) break;
        isize len = (isize)fields[2];
        u8 *source = os_alloc(len + 1);
        if (!source) break;
        for (isize off = 0; off < len;) {
            isize n = os_read(OS_STDIN, source + off, len - off);
            if (n <= 0) goto failed;
            off += n;
        }
        isize size = len * 128 + (1 << 16);
        void *arena = os_alloc(size);
        if (!arena) break;
        MmDoc *doc = mm_parse((String){source, len}, arena, size, MM_DIALECT_MARKDOWN);
        b32 ok = doc && reply(doc, fields[0], fields[1]);
        os_free(arena, size);
        os_free(source, len + 1);
        if (!ok) break;
    }
    if (!status) return 0;
failed:
    os_write(OS_STDERR, S("mausmark_vim: invalid snapshot or processing failure\n"));
    return 1;
}
