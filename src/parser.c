#ifndef MM_PARSER_C
#define MM_PARSER_C

// Share repeated helpers in the AST-only module. Keep native inlining decisions
// separate: parse_doc is already past clang's normal inlining budget.
#if defined(__wasm__) && defined(MAUSMARK_AST_ONLY)
#define MM_WASM_NOINLINE __attribute__((noinline))
#define MM_PARSER_HOT MM_WASM_NOINLINE
#else
#define MM_WASM_NOINLINE
#define MM_PARSER_HOT inline __attribute__((always_inline))
#endif

typedef enum {
    // Text is implicit between tokens.
    TOK_SEAM = 0,  // includes the newline and any stripped prefix on the next line
    TOK_ESCAPE,

    TOK_CODE,
    TOK_EMPH,
    TOK_STRONG,
    TOK_LINK_OPEN,
    TOK_LINK_CLOSE,
    TOK_BANG,      // `!` (emitted only when immediately followed by `[`)
    TOK_AUTOLINK,
    TOK_HTML_INLINE,
    TOK_ANGLE_OPEN,  // retry a partial tag across lines
    TOK_CURLY_OPEN,
    TOK_CURLY_CLOSE,
    TOK_BREAK,      // unescaped backslash at a line ending
    TOK_RAW_AMP,    // escaped '&' cannot start an entity
    TOK_MATH_OPEN,  // retry math across lines
    TOK_MATH_CONT,  // a dollar inside a run; only valid just after a formula
    // These cover their whole construct; tokens inside are kept.
    TOK_WIKI,       // `[[...]]` or `![[...]]`
    TOK_MATH,       // `$...$` or `$$...$$`
    TOK__COUNT
} TokenKind;

enum {
    TOKF_CAN_OPEN = 1,
    TOKF_CAN_CLOSE = 2,
    // An inner-link probe cannot be reused for openers it skipped inside code or HTML.
    TOKF_PROBE_SKIPPED = 4,

    TOKF_SEAM = 8,
    TOKF_WORD_OPEN = 16,    // opener preceded by a word char (intraword start)
    TOKF_WORD_CLOSE = 32,   // closer followed by a word char (intraword end)

    // Escaped backticks can close a span: inside code the backslash is literal.
    TOKF_ESCAPED = 64
};

typedef struct {
    u32 off;  // byte offset in the current inline store
    u32 len;
    u8  kind;
    u8  flags;
    u8  _pad[2];
    // Bracket scans thread the opener stack through match, then cache forward distances.
    // TM_NONE marks a failed search up to that distance. For braces only the next } matters.
    u32 match;
} Token;
#define TM_NONE 0x80000000u

enum {
    IM_EMPH  = 1,
    IM_CODE  = 2,
    IM_LINK  = 4,
    IM_ANGLE = 8,
    IM_CURLY = 16,
    IM_ALL   = IM_EMPH | IM_CODE | IM_LINK | IM_ANGLE | IM_CURLY,
    IM_WIKI  = 32,
    IM_MATH  = 64,
};

static const u8 g_escapee_md[256] = {
    ['\\'] = 1, ['`'] = 1, ['*'] = 1, ['_'] = 1, ['{'] = 1, ['}'] = 1,
    ['['] = 1, [']'] = 1, ['('] = 1, [')'] = 1, ['#'] = 1, ['+'] = 1,
    ['-'] = 1, ['.'] = 1, ['!'] = 1, ['>'] = 1,
};

static const u8 g_escapee_cm[256] = {
    ['!'] = 1, ['"'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1, ['\''] = 1,
    ['('] = 1, [')'] = 1, ['*'] = 1, ['+'] = 1, [','] = 1, ['-'] = 1, ['.'] = 1,
    ['/'] = 1, [':'] = 1, [';'] = 1, ['<'] = 1, ['='] = 1, ['>'] = 1, ['?'] = 1,
    ['@'] = 1, ['['] = 1, ['\\'] = 1, [']'] = 1, ['^'] = 1, ['_'] = 1, ['`'] = 1,
    ['{'] = 1, ['|'] = 1, ['}'] = 1, ['~'] = 1,
};

#if defined(__aarch64__) && !defined(__wasm__)
static inline u8 emphasis_ascii_class(u8 c) {
    u64 cm_space = 0x0000000100003e01ULL & ~(1ULL << 11);
    b32 cmsp = c < 64 && ((cm_space >> (c & 63)) & 1);
    u64 p0 = 0xfc00fffe00000000ULL, p1 = 0x78000001f8000001ULL;
    b32 punct = c < 128 && (((c < 64 ? p0 : p1) >> (c & 63)) & 1);
    return (u8)((cmsp << 1) | (punct << 2));
}
#endif

static inline b32 is_ascii_punct(u8 c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
           (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

static inline b32 cm_flank_space(u32 uc);
static inline b32 cm_flank_punct(u32 uc);

static int cm_flank_utf8_next(String s, isize pos, u32 *cp) {
    if (pos >= s.len) return 0;
    u8 a = s.data[pos];
    if (a < 0x80) { *cp = a; return 1; }
    int n = (a >= 0xC2 && a <= 0xDF) ? 2
          : (a >= 0xE0 && a <= 0xEF) ? 3
          : (a >= 0xF0 && a <= 0xF4) ? 4 : 0;
    if (!n || pos + n > s.len) return 0;
    for (int i = 1; i < n; i += 1) {
        if ((s.data[pos + i] & 0xC0) != 0x80) return 0;
    }
    if (n == 2) {
        *cp = ((u32)(a & 0x1F) << 6) | (u32)(s.data[pos + 1] & 0x3F);
    } else if (n == 3) {
        *cp = ((u32)(a & 0x0F) << 12) | ((u32)(s.data[pos + 1] & 0x3F) << 6)
            | (u32)(s.data[pos + 2] & 0x3F);
        if (*cp < 0x800 || (*cp >= 0xD800 && *cp < 0xE000)) return 0;
    } else {
        *cp = ((u32)(a & 0x07) << 18) | ((u32)(s.data[pos + 1] & 0x3F) << 12)
            | ((u32)(s.data[pos + 2] & 0x3F) << 6) | (u32)(s.data[pos + 3] & 0x3F);
        if (*cp < 0x10000 || *cp >= 0x110000) return 0;
    }
    return n;
}

static MM_WASM_NOINLINE u32 cm_flank_after(String s, isize pos) {
    u32 cp;
    int used = cm_flank_utf8_next(s, pos, &cp);
    return used > 1 ? cp : 0xFFFD;
}

static u32 cm_flank_before(String s, isize end) {
    isize start = end - 1;
    while (start > 0 && end - start < 4 && (s.data[start] & 0xC0) == 0x80) start -= 1;
    u32 cp;
    int used = cm_flank_utf8_next((String){s.data, end}, start, &cp);
    return used == end - start && used > 1 ? cp : 0xFFFD;
}

static inline b32 is_word_char(u8 c) {
    return c != 0 && c < 0x80 && !char_is_space(c) && !is_ascii_punct(c);
}

static inline b32 cm_tag_char(u8 c) { return char_is_alnum(c) || c == '-'; }
static inline b32 cm_attr_start(u8 c) { return char_is_alpha(c) || c == '_' || c == ':'; }
static inline b32 cm_attr_char(u8 c) {
    return char_is_alnum(c) || c == '_' || c == '.' || c == ':' || c == '-';
}
static inline b32 cm_scheme_char(u8 c) {
    return char_is_alnum(c) || c == '+' || c == '.' || c == '-';
}

static inline b32 cm_local_char(u8 c) {
    static const u8 ok[256] = {
        ['-'] = 1, ['.'] = 1, ['!'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1,
        ['\''] = 1, ['*'] = 1, ['+'] = 1, ['/'] = 1, ['='] = 1, ['?'] = 1, ['^'] = 1,
        ['_'] = 1, ['`'] = 1, ['{'] = 1, ['|'] = 1, ['}'] = 1, ['~'] = 1,
    };
    return char_is_alnum(c) || ok[c];
}

static inline b32 cm_tag_ws(u8 c) { return c == ' ' || c == '\t' || c == '\n'; }

static b32 cm_domain_ok(const u8 *s, isize n) {
    for (isize k = 0;;) {
        isize a = k;
        if (k >= n || !char_is_alnum(s[k])) return 0;
        k += 1;
        while (k < n && (char_is_alnum(s[k]) || s[k] == '-')) k += 1;
        if (s[k - 1] == '-' || k - a > 63) return 0;
        if (k == n) return 1;
        if (s[k] != '.') return 0;
        k += 1;
    }
}

// Each pass visits openers in order. A line miss must not suppress a paragraph retry.
typedef struct { isize comment, cdata, declaration, pi; } AngleMisses;

static isize html_end(const u8 *d, isize i, isize end, u8 c, int width, isize *miss) {
    if (end <= *miss) return -1;
    isize bound = end - width + 1;
    while (i < bound) {
        i = find_any4(d, i, bound, c, c, c, c);
        if (i == bound) break;
        if ((width < 3 || d[i + 1] == c) && d[i + width - 1] == '>') return i + width;
        i += 1;
    }
    *miss = end;
    return -1;
}

// Only -1 (incomplete at the line boundary) warrants a multiline retry; 0 rejects.
static isize scan_angle_cm(const u8 *d, isize i, isize le, u8 *kind, AngleMisses *miss) {
    {
        isize j = find_any4(d, i + 1, le, '>', '<', ' ', '\t');
        if (j < le && d[j] == '>' && j > i + 1) {
            const u8 *s = d + i + 1;
            isize n = j - (i + 1);
            if (char_is_alpha(s[0])) {
                isize k = 1;
                while (k < n && k < 32 && cm_scheme_char(s[k])) k += 1;
                if (k >= 2 && k < n && s[k] == ':') {
                    isize c = k + 1;
                    while (c < n && s[c] >= 0x20 && s[c] != 0x7F) c += 1;
                    if (c == n) {
                        *kind = (u8)TOK_AUTOLINK;
                        return j + 1 - i;
                    }
                }
            }
            isize at = 0;
            while (at < n && cm_local_char(s[at])) at += 1;
            if (at > 0 && at < n && s[at] == '@' && cm_domain_ok(s + at + 1, n - at - 1)) {
                *kind = (u8)TOK_AUTOLINK;
                return j + 1 - i;
            }
        }
    }

    if (i + 1 < le && d[i + 1] == '!') {
        if (i + 3 < le && d[i + 2] == '-' && d[i + 3] == '-') {
            isize e = i + 4;
            if (e >= le) return -1;
            if (d[e] == '>') {
                *kind = (u8)TOK_HTML_INLINE;
                return e + 1 - i;
            }
            if (d[e] == '-' && e + 1 < le && d[e + 1] == '>') {
                *kind = (u8)TOK_HTML_INLINE;
                return e + 2 - i;
            }
            e = html_end(d, e, le, '-', 3, &miss->comment);
            if (e < 0) return -1;
            *kind = (u8)TOK_HTML_INLINE;
            return e - i;
        }
        if (i + 8 < le && d[i + 2] == '[' && d[i + 3] == 'C' && d[i + 4] == 'D' &&
            d[i + 5] == 'A' && d[i + 6] == 'T' && d[i + 7] == 'A' && d[i + 8] == '[') {
            isize e = html_end(d, i + 9, le, ']', 3, &miss->cdata);
            if (e < 0) return -1;
            *kind = (u8)TOK_HTML_INLINE;
            return e - i;
        }
        if (i + 2 >= le) return -1;
        if (!char_is_alpha(d[i + 2])) return 0;
        isize e = html_end(d, i + 3, le, '>', 1, &miss->declaration);
        if (e < 0) return -1;
        *kind = (u8)TOK_HTML_INLINE;
        return e - i;
    }
    if (i + 1 < le && d[i + 1] == '?') {
        isize e = html_end(d, i + 2, le, '?', 2, &miss->pi);
        if (e < 0) return -1;
        *kind = (u8)TOK_HTML_INLINE;
        return e - i;
    }

    isize t = i + 1;
    b32 closing = 0;
    if (t < le && d[t] == '/') {
        closing = 1;
        t += 1;
    }
    if (t >= le) return -1;
    if (!char_is_alpha(d[t])) return 0;
    t += 1;
    while (t < le && cm_tag_char(d[t])) t += 1;
    if (closing) {
        while (t < le && cm_tag_ws(d[t])) t += 1;
        if (t >= le) return -1;
        if (d[t] != '>') return 0;
        *kind = (u8)TOK_HTML_INLINE;
        return t + 1 - i;
    }
    for (;;) {
        isize ws = t;
        while (t < le && cm_tag_ws(d[t])) t += 1;
        if (t >= le) return -1;
        if (d[t] == '>') {
            *kind = (u8)TOK_HTML_INLINE;
            return t + 1 - i;
        }
        if (d[t] == '/') {
            if (t + 1 >= le) return -1;
            if (d[t + 1] != '>') return 0;
            *kind = (u8)TOK_HTML_INLINE;
            return t + 2 - i;
        }
        if (t == ws || !cm_attr_start(d[t])) return 0;
        t += 1;
        while (t < le && cm_attr_char(d[t])) t += 1;
        isize before_eq = t;
        while (t < le && cm_tag_ws(d[t])) t += 1;
        if (t < le && d[t] != '=') {
            t = before_eq;   // no value: the whitespace belongs to the next attribute
            continue;
        }
        if (t >= le) return -1;
        t += 1;
        while (t < le && cm_tag_ws(d[t])) t += 1;
        if (t >= le) return -1;
        u8 q = d[t];
        if (q == '"' || q == '\'') {
            isize e = find_any4(d, t + 1, le, q, q, q, q);
            if (e >= le) return -1;
            t = e + 1;
        } else {
            isize v = t;
            while (t < le && !cm_tag_ws(d[t]) && d[t] != '"' && d[t] != '\'' &&
                   d[t] != '=' && d[t] != '<' && d[t] != '>' && d[t] != '`') t += 1;
            if (t == v) return 0;
        }
    }
}

static isize scan_angle(const u8 *d, isize i, isize le, u8 *kind, u8 cm, AngleMisses *miss) {
    if (cm) return scan_angle_cm(d, i, le, kind, miss);

    if (i + 3 < le && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
        isize e = html_end(d, i + 4, le, '-', 3, &miss->comment);
        if (e < 0) return 0;
        *kind = (u8)TOK_HTML_INLINE;
        return e - i;
    }
    isize t = i + 1;
    if (t < le && d[t] == '/') {
        t += 1;
        if (t < le && char_is_alpha(d[t])) {
            t += 1;
            while (t < le && char_is_alnum(d[t])) t += 1;
            goto html_tag_tail;
        }
    } else if (t < le && char_is_alpha(d[t])) {
        t += 1;
        while (t < le && char_is_alnum(d[t])) t += 1;
        if (t >= le || d[t] == '>' || d[t] == '/' || d[t] == ' ' || d[t] == '\t')
            goto html_tag_tail;
    }

    {
        isize j = find_any4(d, i + 1, le, '>', '<', ' ', '\t');
        if (j < le && d[j] == '>' && j > i + 1 &&
            find_any4(d, i + 1, j, '\n', '\n', '\n', '\n') == j) {
            b32 has_at = find_any4(d, i + 1, j, '@', '@', '@', '@') < j;
            b32 has_colon = find_any4(d, i + 1, j, ':', ':', ':', ':') < j;
            isize len = j - (i + 1);
            const u8 *s = d + i + 1;
            b32 is_url = has_colon && (
                (len >= 5 && s[0]=='h' && s[1]=='t' && s[2]=='t' && s[3]=='p' && s[4]==':') ||
                (len >= 6 && s[0]=='h' && s[1]=='t' && s[2]=='t' && s[3]=='p' && s[4]=='s' && s[5]==':') ||
                (len >= 4 && s[0]=='f' && s[1]=='t' && s[2]=='p' && s[3]==':')
            );
            b32 is_email = !is_url && has_at && !has_colon;
            if (is_url || is_email) {
                *kind = (u8)TOK_AUTOLINK;
                return j + 1 - i;
            }
        }
    }

    t = i + 1;
    if (t < le && d[t] == '/') t += 1;
    if (t >= le || !char_is_alpha(d[t])) return 0;
    t += 1;
    while (t < le && char_is_alnum(d[t])) t += 1;

html_tag_tail:
    {
        isize e = t;
        for (;;) {
            e = find_any4(d, e, le, '>', '<', '"', '\'');
            if (e >= le) break;
            u8 q = d[e];
            if (q != '"' && q != '\'') break;
            e = find_any4(d, e + 1, le, q, q, q, q);
            if (e >= le) return 0;
            e += 1;
        }
        if (e < le && d[e] == '>') {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 1 - i;
        }
        return 0;
    }
}

static MM_WASM_NOINLINE inline isize indent_unit(const u8 *d, isize pos, isize e) {
    isize i = pos;
    isize sp = 0;
    while (sp < 4 && i < e && d[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (sp == 4) return i - pos;
    if (i < e && d[i] == '\t') return i + 1 - pos;
    return 0;
}

static inline isize item_indent(const u8 *d, isize pos, isize e, u8 partial) {
    isize i = pos;
    while (i - pos < 4 && i < e && d[i] == ' ') i += 1;
    isize sp = i - pos;
    if (sp == 4) return sp;
    if (i < e && d[i] == '\t') return sp + 1;
    return partial < 4 && sp >= partial ? sp : 0;
}

typedef struct { const char *name; u8 len; } TagName;

static const TagName g_block_tags[] = {
    {"p", 1}, {"div", 3}, {"blockquote", 10}, {"pre", 3}, {"table", 5},
    {"dl", 2}, {"ol", 2}, {"ul", 2}, {"address", 7}, {"script", 6},
    {"noscript", 8}, {"form", 4}, {"fieldset", 8}, {"iframe", 6}, {"math", 4},
    {"ins", 3}, {"del", 3}, {"h1", 2}, {"h2", 2}, {"h3", 2}, {"h4", 2},
    {"h5", 2}, {"h6", 2}, {"hr", 2},
};

static const TagName g_cm_rawtext_tags[] = {
    {"pre", 3}, {"script", 6}, {"style", 5}, {"textarea", 8},
};

static const TagName g_cm_block_tags[] = {
    {"address", 7}, {"article", 7}, {"aside", 5}, {"base", 4}, {"basefont", 8},
    {"blockquote", 10}, {"body", 4}, {"caption", 7}, {"center", 6}, {"col", 3},
    {"colgroup", 8}, {"dd", 2}, {"details", 7}, {"dialog", 6}, {"dir", 3},
    {"div", 3}, {"dl", 2}, {"dt", 2}, {"fieldset", 8}, {"figcaption", 10},
    {"figure", 6}, {"footer", 6}, {"form", 4}, {"frame", 5}, {"frameset", 8},
    {"h1", 2}, {"h2", 2}, {"h3", 2}, {"h4", 2}, {"h5", 2}, {"h6", 2},
    {"head", 4}, {"header", 6}, {"hr", 2}, {"html", 4}, {"iframe", 6},
    {"legend", 6}, {"li", 2}, {"link", 4}, {"main", 4}, {"menu", 4},
    {"menuitem", 8}, {"nav", 3}, {"noframes", 8}, {"ol", 2}, {"optgroup", 8},
    {"option", 6}, {"p", 1}, {"param", 5}, {"search", 6}, {"section", 7},
    {"summary", 7}, {"table", 5}, {"tbody", 5}, {"td", 2}, {"tfoot", 5},
    {"th", 2}, {"thead", 5}, {"title", 5}, {"tr", 2}, {"track", 5}, {"ul", 2},
};

static b32 tag_in(const TagName *tags, isize count, String name) {
    for (isize t = 0; t < count; t += 1) {
        if ((isize)tags[t].len != name.len) continue;
        isize j = 0;
        while (j < name.len && ascii_lower(name.data[j]) == (u8)tags[t].name[j]) j += 1;
        if (j == name.len) return 1;
    }
    return 0;
}

static b32 is_html_block_start(const u8 *d, isize s, isize e) {
    if (s + 1 >= e || d[s] != '<') return 0;
    isize i = s + 1;
    if (d[i] == '!') return 1;
    if (d[i] == '/') i += 1;
    isize ts = i;
    while (i < e && char_is_alnum(d[i])) i += 1;
    isize len = i - ts;
    if (len == 0 || len > 10) return 0; // longest block tag: "blockquote"
    for (isize t = 0; t < (isize)(sizeof g_block_tags / sizeof *g_block_tags); t += 1) {
        if ((isize)g_block_tags[t].len != len) continue;
        const char *tag = g_block_tags[t].name;
        isize j = 0;
        while (j < len && ascii_lower(d[ts + j]) == (u8)tag[j]) j += 1;
        if (j == len) return 1;
    }
    return 0;
}

typedef struct {
    const u8 *escapee;
    u32 inline_mask;
    u8 flanking_cm;
    u8 fenced_code;
    u8 custom_block;
    u8 angle_cm;
    u8 para_interrupt_cm;
    u8 html_block_cm;
    u8 list_cm;
    u8 indent_cm;
    u8 atx_close_cm;
    u8 emph_runs_cm;
    u8 code_span_all_sp;
    u8 break_backslash;
    u8 link_cm;
    u8 escape_amp_raw;    // escaped '&' stays distinct from entity-decodable text
    u8 table_cell;        // table syntax removes pipe escapes even in raw fields
} ParseRules;

static const ParseRules g_md_rules = {
    .escapee = g_escapee_md, .inline_mask = IM_ALL, .custom_block = 1,
};
static const ParseRules g_cm_rules = {
    .escapee = g_escapee_cm, .inline_mask = IM_ALL & ~(u32)IM_CURLY,
    .flanking_cm = 1, .fenced_code = 1,
    .angle_cm = 1, .para_interrupt_cm = 1,
    .html_block_cm = 1, .list_cm = 1, .indent_cm = 1,
    .atx_close_cm = 1, .emph_runs_cm = 1,
    .code_span_all_sp = 1, .break_backslash = 1, .link_cm = 1,
    .escape_amp_raw = 1,
};

enum { BRACE_SPAN_MAX = 65535 };

typedef struct {
    Arena *a;
    isize n;
    const u8 *doc;
    isize doc_len;
    int ref_def_count;
} Emit;

static inline isize node_index(const Arena *a, const MmNode *n) {
    return (isize)(n - (const MmNode *)a->base);
}
static inline isize node_total(const Emit *e) { return e->n; }

// Cap the arena once so every node index and subtree end fits in a signed 32-bit field.
static isize main_arena_cap(isize main_size) {
    if (main_size / (isize)sizeof(MmNode) > INT32_MAX)
        return (isize)((i64)INT32_MAX * (i64)sizeof(MmNode));
    return main_size;
}

static inline __attribute__((always_inline)) MmNode *reserve_nodes(Emit *e, isize count) {
    return arena_alloc_array_nozero(e->a, count, sizeof(MmNode));
}

static MM_PARSER_HOT MmNode *node_create(Emit *e, MmNodeType type) {
    MmNode *n = reserve_nodes(e, 1);
    if (!n) return NULL;
    e->n += 1;
    *n = (MmNode){.type = (u8)type, .skip = (i32)e->n};
    return n;
}

static inline void node_close(Emit *e, MmNode *n) {
    if (n) n->skip = (i32)e->n;
}

static inline void node_set_text(Emit *e, MmNode *n, String s) {
    if (!n) return;
    if (!s.data || s.len <= 0) { n->text_off = 0; n->text_len = 0; return; }
    n->text_off = (u32)(s.data - e->doc);
    n->text_len = (u32)s.len;
}

static inline __attribute__((always_inline)) MmNode *emit_slice_node(Emit *e, u32 off, u32 len, u8 type, u8 join, i16 aux) {
    MmNode *n = reserve_nodes(e, 1);
    if (!n) return NULL;
    e->n += 1;
    *n = (MmNode){.type = type, .level = join, .aux = aux, .skip = (i32)e->n,
                  .text_off = off, .text_len = len};
    return n;
}

static MmNode *emit_one(Emit *e, String s, u8 type, u8 join) {
    return emit_slice_node(e, s.len ? (u32)(s.data - e->doc) : 0, (u32)s.len, type, join, 0);
}

static MM_WASM_NOINLINE void emit_link_field(Emit *e, MmNodeType type, String s, int keep_empty) {
    if (!s.data || (s.len <= 0 && !keep_empty)) return;
    MmNode *n = node_create(e, type);
    if (!n) return;
    n->text_off = (u32)(s.data - e->doc);
    n->text_len = (u32)s.len;
}

static inline __attribute__((always_inline)) void emit_link_fields(Emit *e, String url, String title, String label) {
    emit_link_field(e, MM_NODE_URL, url, 0);
    emit_link_field(e, MM_NODE_TITLE, title, 1);
    emit_link_field(e, MM_NODE_LABEL, label, 0);
}

typedef struct { u32 off, len; } Seg;

typedef struct {
    Emit *e;
    Arena *arena;
    Arena *scratch;
    const ParseRules *dl;
    int allow_break;
    // Joined text is scratch. Map every emitted slice back to doc before releasing it.
    const u8 *doc;
    const u8 *gd;         // the inline run's byte store (== doc when segs is NULL)
    const Seg *segs;      // segments the copy was joined from; NULL if zero-copy
    isize nseg;
    isize seg_index, seg_start; // last mapped segment and its joined-store offset
    // The newline bitmap indexes doc, not the joined copy.
    const u64 *nl;
#ifdef BENCH_STATS
    isize first_nl;
#endif
    int multiline;
    int ws_at_nl;
    int no_inner_link;    // resolving link text: images form, links do not
    int nest_depth;
    const Token *tk_end;  // end of the full token array, even in a nested range
    // Nested brace and link probes can revisit the same input exponentially.
    // Share one budget per leaf; exhausted probes leave braces literal.
    isize *brace_fuel;
    struct TitleSeeks *titles; // shared by the leaf's nested ranges
    // Cache the newline-free interval [nl_lo, nl_hi) to avoid rescanning long lines for each {.
    isize nl_lo, nl_hi;
    int nl_found;
} Parser;

enum { NEST_DEPTH_MAX = 32 };

static MM_WASM_NOINLINE int is_blank(String s) {
    for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    return 1;
}

static MM_PARSER_HOT int setext_underline(String line) {
    if (line.len < 1) return 0;
    u8 c = line.data[0];
    if (c != '=' && c != '-') return 0;
    for (int i = 1; i < line.len; i += 1) {
        if (line.data[i] != c) return 0;
    }
    return c == '=' ? 1 : 2;
}

static int setext_underline_cm(String line) {
    while (line.len > 0 && (line.data[line.len - 1] == ' ' || line.data[line.len - 1] == '\t'))
        line.len -= 1;
    return setext_underline(line);
}

// A definition title runs to the last closer on its line, so it may hold its own quotes.
static int parse_title_line(String line, String *title) {
    isize i = 0, e = line.len;
    while (i < e && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    while (e > i && (line.data[e - 1] == ' ' || line.data[e - 1] == '\t')) e -= 1;
    if (e - i < 2) return 0;
    u8 q = line.data[i];
    if (q != '"' && q != '\'' && q != '(') return 0;
    if (line.data[e - 1] != (q == '(' ? ')' : q)) return 0;
    *title = str_slice(line, i + 1, e - i - 2);
    return 1;
}

// The last search per delimiter. Without it, every unclosed title scans to the paragraph's end.
typedef struct { const u8 *from, *close, *paren, *end; } TitleSeek;
typedef struct TitleSeeks {
    TitleSeek by[3];
    Arena *scratch;
    String leaf;
    u8 *bare_miss;
    const u8 *no_angle_from, *no_angle_end;
} TitleSeeks;

// Markdown inline titles end at the first delimiter that only blanks separate from `)`.
static int md_title_close(String s, int i, u8 close, TitleSeeks *seeks) {
    TitleSeek *k = &seeks->by[close == '"' ? 0 : close == '\'' ? 1 : 2];
    const u8 *from = s.data + i, *end = s.data + s.len;
    int known = k->from && from >= k->from && (k->close ? from <= k->close : end <= k->end);
    if (!known) {
        *k = (TitleSeek){from, NULL, NULL, end};
        for (isize j = i; (j = find_any4(s.data, j, s.len, close, close, close, close)) < s.len;) {
            isize esc = j, t = j + 1;
            if (close == ')') while (esc > i && s.data[esc - 1] == '\\') esc -= 1;
            while (t < s.len && (s.data[t] == ' ' || s.data[t] == '\t')) t += 1;
            if (t < s.len && s.data[t] == ')' && !((j - esc) & 1)) {
                k->close = s.data + j;
                k->paren = s.data + t;
                break;
            }
            j = t;
        }
    }
    return k->close && k->paren < end ? (int)(k->close - s.data) : (int)s.len;
}

// A destination can end at a close or at whitespace at depth zero. Walking
// backwards, each ')' adds one available level and '(' consumes one. A
// blank can end the innermost level but cannot close a surrounding pair.
// Only index long failures; nested scans share the leaf's scratch tail.
static void index_bare_misses(TitleSeeks *seeks, int cm) {
    String s = seeks->leaf;
    u8 *miss = arena_alloc_tail(seeks->scratch, (s.len + 7) >> 3);
    if (!miss) return;
    int levels = 0;
    for (isize j = s.len; j-- > 0;) {
        u8 c = s.data[j];
        if (c == '(' || c == ')') {
            isize k = j;
            while (k && s.data[k - 1] == '\\') k--;
            if (!((j - k) & 1)) {
                if (c == ')') levels++;
                else if (levels) levels--;
            }
        } else if (c == ' ' || c == '\t' || (cm && c == '\n')) {
            if (cm || !levels) levels = 1;
        }
        if (!levels) miss[j >> 3] |= (u8)(1u << (j & 7));
    }
    seeks->bare_miss = miss;
}

static int scan_destination(String s, int i, int require_close, String *url, String *title, int *end,
                            const ParseRules *dl, TitleSeeks *seeks) {
    *title = (String){0};
    if (i >= s.len) return 0;
    int inline_cm = require_close && dl->link_cm;
    const u8 *limit = s.data + s.len;
    if (s.data[i] == '<') {
        int start = ++i;
        if (seeks && seeks->no_angle_from && s.data + start >= seeks->no_angle_from &&
            limit <= seeks->no_angle_end) return 0;
        for (;;) {
            i = (int)find_any4(s.data, i, s.len, '>', '\\', inline_cm ? '\n' : '>', inline_cm ? '<' : '>');
            if (i >= s.len || s.data[i] == '>') break;
            if (s.data[i] != '\\') return 0;
            // Markdown.pl ends the destination at `\>`, as in <C:\dir\>.
            i += (i + 1 < s.len && dl->escapee[s.data[i + 1]] && (dl->link_cm || s.data[i + 1] != '>')) ? 2 : 1;
        }
        if (i >= s.len) {
            if (seeks) {
                seeks->no_angle_from = s.data + start;
                seeks->no_angle_end = limit;
            }
            return 0;
        }
        *url = str_slice(s, start, i - start);
        i += 1;
    } else {
        int start = i, depth = 0;
        if (seeks && seeks->bare_miss) {
            isize at = s.data + i - seeks->leaf.data;
            if (seeks->bare_miss[at >> 3] & (1u << (at & 7))) return 0;
        }
        isize term = find_any4(s.data, i, s.len, ' ', '\t', ')', inline_cm ? '\n' : ')');
        isize cplx = find_any4(s.data, i, term, '\\', '(', '\\', '(');
        if (cplx >= term || (term == s.len && seeks)) {
            i = (int)term;
        } else {
            for (i = start; i < s.len; i += 1) {
                u8 c = s.data[i];
                if (c == '\\' && i + 1 < s.len && dl->escapee[s.data[i + 1]]) { i += 1; continue; }
                if (inline_cm && c == '\n') break;
                if (c == '(') { depth += 1; continue; }
                if (c == ')') {
                    if (depth == 0) break;
                    depth -= 1;
                    continue;
                }
                if ((c == ' ' || c == '\t') && (depth == 0 || inline_cm)) break;
            }
        }
        if (seeks && (i == s.len || depth)) {
            if (i - start >= 256 && seeks->scratch && !seeks->bare_miss)
                index_bare_misses(seeks, inline_cm);
            return 0;
        }
        if ((i == start && !(require_close && i < s.len && s.data[i] == ')')) || depth != 0) return 0;
        *url = str_slice(s, start, i - start);
    }
    int url_end = i;
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t' || (inline_cm && s.data[i] == '\n'))) i += 1;
    if (i < s.len && s.data[i] != ')') {
        if (inline_cm && i == url_end) return 0;
        if (!require_close) {
            *end = (int)s.len;
            return parse_title_line(str_slice(s, i, s.len - i), title);
        }
        u8 q = s.data[i];
        if (q != '"' && q != '\'' && q != '(') return 0;
        u8 close = q == '(' ? ')' : q;
        u8 invalid = inline_cm && q == '(' ? '(' : close;
        int start = ++i;
        if (!inline_cm) i = md_title_close(s, i, close, seeks);
        else for (;;) {
            i = (int)find_any4(s.data, i, s.len, close, '\\', invalid, '\\');
            if (i >= s.len || s.data[i] == close) break;
            if (s.data[i] != '\\') return 0;
            i += (i + 1 < s.len && dl->escapee[s.data[i + 1]]) ? 2 : 1;
        }
        if (i >= s.len) return 0;
        *title = str_slice(s, start, i - start);
        i += 1;
        while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t' || (inline_cm && s.data[i] == '\n'))) i += 1;
    }
    if (require_close && (i >= s.len || s.data[i] != ')')) return 0;
    *end = i;
    return 1;
}

enum { CM_LABEL_MAX = 999 }; // characters, not bytes

// Inlining it grows the WASM parser.
static __attribute__((noinline)) int cm_label_fits(String label) {
    if (label.len <= CM_LABEL_MAX) return 1;
    isize count = 0;
    for (isize i = 0; i < label.len && count <= CM_LABEL_MAX; i += 1) count += (label.data[i] & 0xC0) != 0x80;
    return count <= CM_LABEL_MAX;
}

static int ref_label_end(String s, int i, const ParseRules *dl) {
    if (!dl->link_cm) return (int)find_any4(s.data, i, s.len, ']', ']', ']', ']');
    int start = i, blank = 1;
    for (; i < s.len; i += 1) {
        u8 c = s.data[i];
        if (c == '\\' && i + 1 < s.len && dl->escapee[s.data[i + 1]]) { i += 1; blank = 0; continue; }
        if (c == '[') break;
        // `[]` is the collapsed form, but a label of blanks alone is malformed.
        if (c == ']') {
            String label = {s.data + start, i - start};
            return (blank && label.len) || !cm_label_fits(label) ? (int)s.len : i;
        }
        if (!cm_tag_ws(c)) blank = 0;
    }
    return (int)s.len;
}

static int parse_link_def_md(String line, String next, String *id, String *url,
                             String *title, int *used_next) {
    *used_next = 0;
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i += 1;
    if (i > 3) return 0;
    if (i >= line.len || line.data[i] != '[') return 0;
    i += 1;
    int id_start = i;
    i = ref_label_end(line, i, &g_md_rules);
    if (i >= line.len) return 0;
    *id = str_slice(line, id_start, i - id_start);
    i += 1;
    if (i >= line.len || line.data[i] != ':') return 0;
    i += 1;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;

    int end = 0;
    if (!scan_destination(line, i, 0, url, title, &end, &g_md_rules, NULL) || end != line.len) return 0;
    // An empty title is present: its slice has data but no length.
    if (!title->data) *used_next = parse_title_line(next, title);
    return 1;
}

typedef enum {
    PARA_ROOT,
    PARA_LAZY,
    PARA_MD_QUOTE,
} ParagraphContext;

static int paragraph_interrupts(String content, isize indent, b32 lead_tab,
                                const u8 *d, isize abs_cs, isize le,
                                const ParseRules *dl, ParagraphContext context);

static int ref_line_breaks(String doc, isize ls, const ParseRules *dl) {
    isize le = ls, cs = ls, col = 0;
    while (le < doc.len && doc.data[le] != '\n') le += 1;
    while (cs < le && (doc.data[cs] == ' ' || doc.data[cs] == '\t')) {
        col += doc.data[cs] == '\t' ? 4 - (col & 3) : 1;
        cs += 1;
    }
    String c = {doc.data + cs, le - cs};
    if (!c.len) return 1;
    if (col < 4 && (c.data[0] == '=' || c.data[0] == '-') && setext_underline_cm(c)) return 1;
    return paragraph_interrupts(c, col, 0, doc.data, cs, le, dl, PARA_ROOT);
}

typedef struct {
    String id, url, title;
    isize end; // first byte of the next unconsumed line
} CmRefDef;

typedef struct { isize start, end; int present; } CmRefField;
typedef struct {
    CmRefField id, url, title;
    isize end;
} CmRefLocated;

static int scan_ref_def_cm(String doc, isize start, CmRefDef *out, const ParseRules *dl) {
    isize n = doc.len, i = start, lead = 0;
    while (i < n && doc.data[i] == ' ' && lead < 4) { i += 1; lead += 1; }
    if (lead > 3 || i >= n || doc.data[i++] != '[') return 0;
    isize label = i, count = 0;
    int nonspace = 0;
    for (; i < n && count <= CM_LABEL_MAX; i += 1) {
        u8 c = doc.data[i];
        count += (c & 0xC0) != 0x80;
        if (c == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) {
            i += 1; count += 1; nonspace = 1; continue;
        }
        if (c == '[') return 0;
        if (c == ']') { count -= 1; break; }
        if (c == '\n') {
            if (ref_line_breaks(doc, i + 1, dl)) return 0;
        } else if (c != ' ' && c != '\t') nonspace = 1;
    }
    if (i >= n || count > CM_LABEL_MAX || !nonspace || i + 1 >= n || doc.data[i + 1] != ':') return 0;
    String id = {(u8 *)doc.data + label, i - label};
    i += 2;
    while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    if (i < n && doc.data[i] == '\n') {
        if (ref_line_breaks(doc, i + 1, dl)) return 0;
        i += 1;
        while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    }
    if (i >= n || doc.data[i] == '\n') return 0;
    isize ds = i, de = 0;
    if (doc.data[i] == '<') {
        ds = ++i;
        for (; i < n && doc.data[i] != '\n'; i += 1) {
            if (doc.data[i] == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) { i += 1; continue; }
            if (doc.data[i] == '>' || doc.data[i] == '<') break;
        }
        if (i >= n || doc.data[i] != '>') return 0;
        de = i;
        i += 1;
    } else {
        int depth = 0;
        for (; i < n; i += 1) {
#if defined(__aarch64__)
            while (i - ds >= 16 && n - i >= 16) {
                uint8x16_t bytes = vld1q_u8(doc.data + i);
                uint8x16_t special = vorrq_u8(vceqq_u8(bytes, vdupq_n_u8('\\')),
                                             vceqq_u8(bytes, vdupq_n_u8('(')));
                special = vorrq_u8(special, vceqq_u8(bytes, vdupq_n_u8(')')));
                special = vorrq_u8(special, vceqq_u8(bytes, vdupq_n_u8(' ')));
                special = vorrq_u8(special, vceqq_u8(bytes, vdupq_n_u8('\t')));
                special = vorrq_u8(special, vceqq_u8(bytes, vdupq_n_u8('\n')));
                u64 mask = neon_nonzero_mask(special);
                if (mask) { i += __builtin_ctzll(mask) >> 2; break; }
                i += 16;
            }
            if (i >= n) break;
#endif
            u8 c = doc.data[i];
            if (c == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) { i += 1; continue; }
            if (c == '(') { depth += 1; continue; }
            if (c == ')') { if (depth == 0) break; depth -= 1; continue; }
            if (c == ' ' || c == '\t' || c == '\n') break;
        }
        if (depth || ds == i) return 0;
        de = i;
    }
    String url = {(u8 *)doc.data + ds, de - ds};
    int had_space = 0;
    while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) { i += 1; had_space = 1; }
    int bare_valid = i == n || doc.data[i] == '\n';
    if (bare_valid) {
        if (i < n) i += 1;
        *out = (CmRefDef){id, url, {0}, i};
        while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    } else if (!had_space) return 0;

    if (i == n || (doc.data[i] != '"' && doc.data[i] != '\'' && doc.data[i] != '(')) return bare_valid;
    u8 close = doc.data[i] == '(' ? ')' : doc.data[i];
    isize ts = ++i;
    for (; i < n; i += 1) {
        if (doc.data[i] == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) { i += 1; continue; }
        if (doc.data[i] == close) break;
        if (close == ')' && doc.data[i] == '(') return bare_valid;
        if (doc.data[i] == '\n' && ref_line_breaks(doc, i + 1, dl)) return bare_valid;
    }
    if (i == n) return bare_valid;
    String title = {(u8 *)doc.data + ts, i - ts};
    i += 1;
    while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    if (i < n && doc.data[i] != '\n') return bare_valid;
    *out = (CmRefDef){id, url, title, i < n ? i + 1 : n};
    return 1;
}

static int close_tag_at(String line, int i, String name) {
    if (i + 2 + (int)name.len >= line.len + 1) return 0;
    if (line.data[i] != '<' || line.data[i + 1] != '/') return 0;
    int j = i + 2;
    int k = 0;
    while (
        j < line.len && k < name.len && ascii_lower(line.data[j]) == ascii_lower(name.data[k])
    ) {
        j += 1;
        k += 1;
    }
    return k == name.len && j < line.len && line.data[j] == '>';
}

static int line_has_rawtext_close(String line) {
    for (isize i = 0; i + 6 <= line.len; i += 1) {
        if (line.data[i] != '<' || line.data[i + 1] != '/') continue;
        for (isize t = 0; t < countof(g_cm_rawtext_tags); t += 1) {
            String nm = {(u8 *)g_cm_rawtext_tags[t].name, g_cm_rawtext_tags[t].len};
            if (close_tag_at(line, (int)i, nm)) return 1;
        }
    }
    return 0;
}

// Past the opening line only the indentation tells a block's own closer from a nested one.
static int line_has_close_tag(String line, String name, int indent, int opening) {
    if (!opening) {
        int i = 0;
        while (i < line.len && i < indent && line.data[i] == ' ') i += 1;
        return close_tag_at(line, i, name);
    }
    for (int i = 0; i + 2 + (int)name.len < line.len + 1; i += 1) {
        if (close_tag_at(line, i, name)) return 1;
    }
    return 0;
}

// Cache failed seeks too: otherwise every unclosed tag scans to EOF.
// An opener's indentation, 0-3, decides which closers count, so each has its own entry.
typedef struct { i32 from, at; } CloseSeek;
typedef struct { CloseSeek tag[sizeof g_block_tags / sizeof *g_block_tags][4]; } CloseSeeks;

static String html_block_ender(String first) {
    if (first.len < 2 || first.data[0] != '<') return (String){0};
    if (first.data[1] == '?') return S("?>");
    if (first.data[1] != '!') return (String){0};
    if (first.len >= 4 && first.data[2] == '-' && first.data[3] == '-') return S("-->");
    if (first.len >= 9) {
        static const char cdata[] = "![CDATA[";
        isize j = 0;
        while (j < 8 && first.data[1 + j] == (u8)cdata[j]) j += 1;
        if (j == 8) return S("]]>");
    }
    if (first.len >= 3 && char_is_alpha(first.data[2])) return S(">");
    return (String){0};
}

static int html_block_type_cm(String first, int in_paragraph) {
    if (first.len < 2 || first.data[0] != '<') return 0;
    if (first.data[1] == '!' || first.data[1] == '?') return html_block_ender(first).len ? 2 : 0;

    isize i = 1;
    b32 closing = first.data[i] == '/';
    if (closing) i += 1;
    if (i >= first.len || !char_is_alpha(first.data[i])) return 0;
    isize s = i;
    i += 1;
    while (i < first.len && (char_is_alnum(first.data[i]) || first.data[i] == '-')) i += 1;
    String name = str_slice(first, s, i - s);

    b32 delim = i >= first.len || first.data[i] == ' ' || first.data[i] == '\t' ||
                first.data[i] == '>' ||
                (first.data[i] == '/' && i + 1 < first.len && first.data[i + 1] == '>');
    if (delim) {
        if (!closing && tag_in(g_cm_rawtext_tags, countof(g_cm_rawtext_tags), name)) return 1;
        if (tag_in(g_cm_block_tags, countof(g_cm_block_tags), name)) return 6;
    }

    if (in_paragraph) return 0;
    u8 kind = 0;
    isize alen = scan_angle_cm(first.data, 0, first.len, &kind, &(AngleMisses){0});
    if (alen <= 0 || kind != (u8)TOK_HTML_INLINE) return 0;
    for (isize j = alen; j < first.len; j += 1)
        if (first.data[j] != ' ' && first.data[j] != '\t') return 0;
    return 7;
}

static int line_has_ender(String line, String ender) {
    isize limit = line.len - ender.len + 1;
    u8 first = ender.data[0];
    for (isize i = 0; i < limit; i += 1) {
        i = find_any4(line.data, i, limit, first, first, first, first);
        if (i == limit) break;
        isize j = 1;
        while (j < ender.len && line.data[i + j] == ender.data[j]) j += 1;
        if (j == ender.len) return 1;
    }
    return 0;
}

static MM_PARSER_HOT u32 before_line_ending(const u8 *source, u32 next) {
    if (next && source[next - 1] == '\n') next -= 1;
    return next;
}

// Share secondary line searches in WASM; keep bits_next inline in the main
// document, paragraph and token loops.
static MM_PARSER_HOT isize block_line_end(const u64 *nl, isize pos, isize limit) {
    return bits_next(nl, pos, limit);
}

static isize scan_html_block(String input, const u64 *nl, isize start, String first, isize first_end, isize *pos_out,
                             int type, isize indent, CloseSeeks *seeks, int *open_at_eof) {
    const u8 *d = input.data;
    isize n = input.len;
    String ender = {0};
    if (type != 1 && type < 6) ender = html_block_ender(first);
    if (type == 1 || type >= 6 || ender.len) {
        isize pos = start, end = start;
        isize le = first_end;
        for (;;) {
            String line = {(u8 *)d + pos, le - pos};
            int blank = type && is_blank(line);
            if (blank && type >= 6) break;
            pos = le < n ? le + 1 : n;
            end = blank ? pos : le;
            if (type < 6 && (type == 1 ? line_has_rawtext_close(line) : line_has_ender(line, ender))) {
                *pos_out = pos;
                return end;
            }
            if (pos >= n) break;
            le = block_line_end(nl, pos, n);
        }
        *open_at_eof = type > 0 && type < 6;
        *pos_out = pos;
        return end;
    }

    String name = {0};
    int has_close = 0;
    if (first.len >= 2 && first.data[1] != '!') {
        isize i = 1;
        if (first.data[i] == '/') i += 1;
        isize s = i;
        while (i < first.len && char_is_alnum(first.data[i])) i += 1;
        name = str_slice(first, s, i - s);
        has_close = !str_eq_ascii_ci(name, S("hr"));
    }

    isize pos = start;
    isize end = start;
    int found = 0;
    int opening = 1;
    isize blank_end = -1;
    isize blank_pos = -1;
    CloseSeek *seek = NULL;
    if (has_close && seeks) {
        for (isize t = 0; t < countof(seeks->tag); t += 1) {
            if ((isize)g_block_tags[t].len != name.len) continue;
            isize j = 0;
            while (j < name.len && ascii_lower(name.data[j]) == (u8)g_block_tags[t].name[j]) j += 1;
            if (j == name.len) { seek = &seeks->tag[t][indent]; break; }
        }
    }
    isize seek_from = first_end < n ? first_end + 1 : n;
    while (pos < n) {
        isize line_start = pos;
        if (seek && blank_end >= 0 && seek->from && line_start >= seek->from && line_start <= seek->at) {
            if (seek->at < n) {
                found = 1;
                end = block_line_end(nl, seek->at, n);
                pos = end < n ? end + 1 : n;
            }
            if (seek_from < seek->from) seek->from = (i32)seek_from;
            seek = NULL;
            break;
        }
        isize le = block_line_end(nl, pos, n);
        String line = {(u8 *)d + pos, le - pos};
        pos = le < n ? le + 1 : n;
        if (is_blank(line)) {
            if (!has_close) {
                pos = line_start;
                break;
            }
            if (blank_end < 0) {
                blank_end = end;
                blank_pos = line_start;
            }
            continue;
        }
        end = line_start + line.len;
        if (has_close && line_has_close_tag(line, name, (int)indent, opening)) {
            found = 1;
            if (seek && !opening) *seek = (CloseSeek){(i32)seek_from, (i32)line_start};
            seek = NULL;
            break;
        }
        opening = 0;
    }
    if (seek && seek_from < n) *seek = (CloseSeek){(i32)seek_from, (i32)n};
    if (has_close && !found && blank_end >= 0) {
        end = blank_end;
        pos = blank_pos;
    }
    *pos_out = pos;
    return end;
}

typedef struct {
    const u8 *D;
    isize start;
    isize end;
    Token *t;
    isize n;
    isize dlen;
    const u64 *sp;
} InlineTokens;

static void inline_trim(InlineTokens *g) {
    isize o = g->start, e = g->end;
    while (o < e && (g->D[o] == ' ' || g->D[o] == '\t')) o += 1;
    while (e > o && (g->D[e - 1] == ' ' || g->D[e - 1] == '\t')) e -= 1;
    g->start = o;
    g->end = e;
}

static MM_WASM_NOINLINE inline isize code_span_match(Token *tk, isize n, isize i) {
    isize j = i + 1;
    while (j < n && !(tk[j].kind == (u8)TOK_CODE && tk[j].len == tk[i].len)) j += 1;
    return j;
}

static isize bracket_close(Parser *p, const u8 *D, Token *tk, isize n,
                           isize i, isize end, u32 mask, int budget, int in_brace);
static isize link_close_match(Token *tk, isize n, isize i, isize end_off) {
    return bracket_close(NULL, NULL, tk, n, i, end_off, 0, 0, 0);
}

static isize ref_suffix_end(const u8 *D, isize after, isize end, const ParseRules *dl) {
    if (!dl->link_cm) while (after < end && D[after] == ' ') after += 1;
    if (after >= end || D[after] != '[') return 0;
    String label = {(u8 *)D + after + 1, end - after - 1};
    int close = ref_label_end(label, 0, dl);
    return close < label.len && label.data[close] == ']' ? after + 2 + close : 0;
}

static void probe_mark_skipped(Token *tk, isize first, isize last) {
    for (isize k = first; k < last; k += 1)
        if (tk[k].kind == (u8)TOK_LINK_OPEN) tk[k].flags |= TOKF_PROBE_SKIPPED;
}

// Skip adjacent formulas as a unit when probing link and brace boundaries.
static __attribute__((noinline)) isize cover_last(const Token *tk, isize n, isize i) {
    int math = tk[i].kind == TOK_MATH;
    for (;;) {
        u32 end = tk[i].off + tk[i].len;
        while (i + 1 < n && tk[i + 1].off < end) i += 1;
        if (!math || i + 1 == n || tk[i + 1].off != end || tk[i + 1].kind != TOK_MATH_CONT) return i;
        i += 1;
    }
}

// The first wikilink from token `i` on that no code span, tag or math covers.
static isize wiki_next(Token *tk, isize n, isize i) {
    for (; i < n && tk[i].kind != (u8)TOK_WIKI; i += 1) {
        if (tk[i].kind == (u8)TOK_CODE && !(tk[i].flags & TOKF_ESCAPED)) {
            isize c = code_span_match(tk, n, i);
            if (c < n) i = c;
        } else if (tk[i].kind == (u8)TOK_AUTOLINK || tk[i].kind == (u8)TOK_HTML_INLINE ||
                   tk[i].kind == (u8)TOK_MATH) {
            i = cover_last(tk, n, i);
        }
    }
    return i;
}

typedef struct {
    isize no_end, witness, witness_end;
} LinkProbe;

static __attribute__((noinline)) int has_inner_link(const u8 *D, Token *tk, isize n,
                                  isize open, isize outer_close, const ParseRules *dl,
                                  int reference, LinkProbe *cache, TitleSeeks *seeks) {
    isize end = (isize)tk[outer_close].off;
    if (dl->link_cm && !(tk[open].flags & TOKF_PROBE_SKIPPED)) {
        if (outer_close <= cache->no_end) return 0;
        if (open < cache->witness && end >= cache->witness_end) return 1;
    }
    for (isize j = open + 1; j < outer_close; j += 1) {
        if (tk[j].kind == (u8)TOK_CODE) {
            if (tk[j].flags & TOKF_ESCAPED) continue;
            isize c = code_span_match(tk, n, j);
            if (c < n) {
                probe_mark_skipped(tk, j + 1, c < outer_close ? c : outer_close);
                j = c;
            }
        } else if (tk[j].kind == (u8)TOK_AUTOLINK || tk[j].kind == (u8)TOK_HTML_INLINE) {
            isize endo = (isize)tk[j].off + tk[j].len;
            isize first = j + 1;
            while (j + 1 < outer_close && (isize)tk[j + 1].off + (isize)tk[j + 1].len <= endo) j += 1;
            probe_mark_skipped(tk, first, j + 1);
        } else if (tk[j].kind == (u8)TOK_LINK_OPEN) {
            if (tk[j - 1].kind == (u8)TOK_BANG &&
                tk[j - 1].off + 1 == tk[j].off) {
                if (dl->link_cm) continue;
                isize close = link_close_match(tk, n, j, end);
                if (close < outer_close) j = close;
                continue;
            }
            isize close = link_close_match(tk, n, j, end);
            if (close >= outer_close) continue;
            isize after = (isize)tk[close].off + 1, until;
            if (reference) {
                until = ref_suffix_end(D, after, end, dl);
                if (!until) continue;
            } else {
                if (after >= end || D[after] != '(') continue;
                String body = {(u8 *)D + after + 1, end - after - 1}, url, title;
                int used = 0;
                while (used < body.len && cm_tag_ws(body.data[used])) used += 1;
                if (!scan_destination(body, used, 1, &url, &title, &used, dl, seeks)) continue;
                until = after + 2 + used;
            }
            cache->witness = j;
            cache->witness_end = until;
            return 1;
        } else if (tk[j].kind >= (u8)TOK_WIKI) {
            isize first = j + 1;
            j = cover_last(tk, n, j);
            probe_mark_skipped(tk, first, j + 1);
        }
    }
    cache->no_end = outer_close;
    return 0;
}

// A raw scan across a seam would include the next line's container prefix.
// Use joined text whenever a construct might cross one.
static int inline_zero_copy_ok(const u8 *d, isize dlen, Token *tk, isize n, const ParseRules *dl) {
    TitleSeeks titles = {0};
    for (isize i = 0; i < n;) {
        Token t = tk[i];
        if (t.kind == (u8)TOK_ANGLE_OPEN || t.kind == (u8)TOK_MATH_OPEN) return 0;
        if (t.kind >= (u8)TOK_WIKI) { i = cover_last(tk, n, i) + 1; continue; }
        if (t.kind == (u8)TOK_AUTOLINK || t.kind == (u8)TOK_HTML_INLINE) {
            isize endo = (isize)t.off + t.len;
            i += 1;
            while (i < n && (isize)tk[i].off + (isize)tk[i].len <= endo) i += 1;
            continue;
        }
        if (t.kind == (u8)TOK_CODE) {
            isize j = (t.flags & TOKF_ESCAPED) ? n : code_span_match(tk, n, i);
            if (j < n) {
                for (isize s = i + 1; s < j; s += 1) if (tk[s].flags & TOKF_SEAM) return 0;
                i = j + 1;
            } else {
                i += 1;
            }
            continue;
        }
        if (t.kind == (u8)TOK_LINK_OPEN) {
            isize lend = n;
            for (isize s = i + 1; s < n; s += 1) {
                if (tk[s].flags & TOKF_SEAM) {
                    lend = s;
                    break;
                }
            }
            isize j = i + 1;
            int depth = 0;
            isize close = -1;
            for (; j < lend; j += 1) {
                if (tk[j].kind == (u8)TOK_LINK_OPEN) depth += 1;
                else if (tk[j].kind == (u8)TOK_LINK_CLOSE) {
                    if (depth == 0) {
                        close = j;
                        break;
                    }
                    depth -= 1;
                } else if (tk[j].kind >= (u8)TOK_WIKI) j = cover_last(tk, n, j);
            }
            if (close < 0) return 0;
            isize after = (isize)(tk[close].off + tk[close].len);
            if (after < dlen && d[after] == '(' && lend < n) {
                String line = {(u8 *)d + after + 1, (isize)tk[lend].off - (after + 1)};
                int at = 0, end = 0;
                while (at < line.len && (line.data[at] == ' ' || line.data[at] == '\t')) at += 1;
                String url, title;
                if (!scan_destination(line, at, 1, &url, &title, &end, dl, &titles)) return 0;
            }
        }
        i += 1;
    }
    return 1;
}

static isize scan_inline_into(String input, isize off, isize len, const u64 *sp,
                              Token *t, isize count, u32 mask, const ParseRules *dl,
                              int seg_has_next, int seg_bounded, isize capacity);

static MM_WASM_NOINLINE inline isize scan_inline(String input, isize off, isize len, const u64 *sp,
                                Token *t, isize count, u32 mask,
                                const ParseRules *dl, int seg_has_next, int seg_bounded) {
    return scan_inline_into(input, off, len, sp, t, count, mask, dl, seg_has_next, seg_bounded,
                            count + len);
}

typedef void (*SegRunFn)(void *ctx, u32 off, u32 len);

static void seg_locate(Parser *p, isize at) {
    if (at < p->seg_start) {
        p->seg_index = 0;
        p->seg_start = 0;
    }
    while (p->seg_index + 1 < p->nseg && at > p->seg_start + (isize)p->segs[p->seg_index].len) {
        p->seg_start += p->segs[p->seg_index].len + 1;
        p->seg_index++;
    }
}

static void seg_visit_runs(Parser *p, isize cs, isize ce,
                           SegRunFn fn, void *ctx) {
    seg_locate(p, cs);
    isize pos = p->seg_start;
    u32 pend_off = 0, pend_len = 0;
    int have_pend = 0;
    for (isize i = p->seg_index; i < p->nseg && pos < ce; i += 1) {
        Seg sg = p->segs[i];
        // The newline belongs to the preceding segment; stripped prefixes leave gaps.
        isize seg_cs = pos, seg_ce = pos + sg.len + (i + 1 < p->nseg);
        isize a = seg_cs > cs ? seg_cs : cs;
        isize b = seg_ce < ce ? seg_ce : ce;
        if (b > a) {
            u32 doc_off = sg.off + (u32)(a - seg_cs);
            u32 doc_len = (u32)(b - a);
            if (have_pend && pend_off + pend_len == doc_off) {
                pend_len += doc_len;
            } else {
                if (have_pend) fn(ctx, pend_off, pend_len);
                pend_off = doc_off; pend_len = doc_len; have_pend = 1;
            }
        }
        pos = seg_ce;
    }
    if (have_pend) fn(ctx, pend_off, pend_len);
}

typedef struct { u32 off; u32 len; int n; } OneRun;
static void one_run_cb(void *ctx_, u32 off, u32 len) {
    OneRun *r = ctx_;
    if (r->n == 0) { r->off = off; r->len = len; }
    r->n += 1;
}

static String p_doc(Parser *p, String s) {
    if (!p->segs || !s.data) return s;
    if (s.len == 0) {
        isize at = s.data - p->gd;
        seg_locate(p, at);
        Seg sg = p->segs[p->seg_index];
        if (at <= p->seg_start + (isize)sg.len)
            return (String){(u8 *)p->doc + sg.off + (at - p->seg_start), 0};
        return (String){0};
    }
    OneRun r = {0, 0, 0};
    seg_visit_runs(p, s.data - p->gd, s.data - p->gd + s.len, one_run_cb, &r);
    if (r.n != 1) return (String){0};
    return (String){(u8 *)p->doc + r.off, r.len};
}

static inline i16 text_aux(const Parser *p, u8 type) {
    return (type == (u8)MM_NODE_TEXT && !p->ws_at_nl) ? (i16)MM_TEXT_NO_WS_NL : 0;
}

typedef struct { Parser *p; u8 type; u8 join; } ChunkCtx;
static void emit_chunk_cb(void *ctx_, u32 off, u32 len) {
    ChunkCtx *e = ctx_;
    emit_slice_node(e->p->e, len ? off : 0, len, e->type, e->join, text_aux(e->p, e->type));
    e->join = MM_JOIN_NONE;
}

static void emit_slice_runs(Parser *p, isize ro, isize re, u8 type, u8 join) {
    ChunkCtx e = {p, type, join};
    seg_visit_runs(p, ro, re, emit_chunk_cb, &e);
}

static MM_PARSER_HOT void emit_slice_as(Parser *p, isize ro, isize re, u8 type, u8 join) {
    if (re <= ro) return;
    if (!p->segs) {
        emit_slice_node(p->e, (u32)((p->gd + ro) - p->doc), (u32)(re - ro), type, join, text_aux(p, type));
        return;
    }
    emit_slice_runs(p, ro, re, type, join);
}

static inline __attribute__((always_inline)) void emit_slice(Parser *p, isize ro, isize re, u8 join) {
    emit_slice_as(p, ro, re, (u8)MM_NODE_TEXT, join);
}

static int table_pipe_escape(const u8 *d, isize start, isize end, isize *pipe) {
    for (isize i = start; i < end; i += 1) {
        if (d[i] != '|') continue;
        isize j = i;
        while (j > start && d[j - 1] == '\\') j -= 1;
        if ((i - j) & 1) { *pipe = i; return 1; }
    }
    return 0;
}

static void emit_table_unescaped(Parser *p, isize start, isize end, u8 type, u8 join) {
    isize pos = start, pipe;
    while (table_pipe_escape(p->gd, pos, end, &pipe)) {
        if (pipe - 1 > pos) {
            emit_slice_as(p, pos, pipe - 1, type, join);
            join = MM_JOIN_NONE;
        }
        pos = pipe;
    }
    if (pos < end) emit_slice_as(p, pos, end, type, join);
}

// The npm build otherwise duplicates the bitmap search at seven call sites.
static MM_WASM_NOINLINE inline isize next_line_end(Parser *p, const u8 *D, isize s, isize e);

static void emit_inline_link_field(Parser *p, MmNodeType type, String s, int keep_empty) {
    if (!s.data) return;
    isize start = s.data - p->gd;
    isize pipe;
    if (p->dl->table_cell && table_pipe_escape(p->gd, start, start + s.len, &pipe)) {
        MmNode *field = node_create(p->e, type);
        if (!field) return;
        emit_table_unescaped(p, s.data - p->gd, s.data - p->gd + s.len,
                             (u8)MM_NODE_TEXT, MM_JOIN_NONE);
        node_close(p->e, field);
        return;
    }
    isize end = start + s.len;
    isize cut = p->multiline ? next_line_end(p, p->gd, start, end) : end;
    if (cut < end) {
        MmNode *field = node_create(p->e, type);
        if (!field) return;
        u8 join = MM_JOIN_NONE;
        for (isize ls = start;;) {
            if (cut > ls) emit_slice_as(p, ls, cut, (u8)MM_NODE_TEXT, join);
            else emit_one(p->e, (String){0}, MM_NODE_TEXT, join);
            if (cut >= end) break;
            join = MM_JOIN_NL;
            ls = cut + 1;
            cut = next_line_end(p, p->gd, ls, end);
        }
        node_close(p->e, field);
        return;
    }
    String source = p_doc(p, s);
    if (source.data) {
        emit_link_field(p->e, type, source, keep_empty);
        return;
    }
    MmNode *field = node_create(p->e, type);
    if (!field) return;
    emit_slice_runs(p, start, start + s.len, MM_NODE_TEXT, MM_JOIN_NONE);
    node_close(p->e, field);
}

static void emit_inline_link_fields(Parser *p, String url, String title, String label) {
    emit_inline_link_field(p, MM_NODE_URL, url, 0);
    emit_inline_link_field(p, MM_NODE_TITLE, title, 1);
    emit_inline_link_field(p, MM_NODE_LABEL, label, 0);
}

static void emit_text_lines(Parser *p, const u8 *D, isize ro, isize re);

static void set_image_alt(Parser *p, String alt) {
    if (alt.len == 0 || !alt.data) return;
    isize off = alt.data - p->gd;
    isize pipe;
    if (p->dl->table_cell && table_pipe_escape(p->gd, off, off + alt.len, &pipe)) {
        emit_table_unescaped(p, off, off + alt.len, (u8)MM_NODE_TEXT, MM_JOIN_NONE);
        return;
    }
    emit_text_lines(p, p->gd, off, off + alt.len);
}

static MM_WASM_NOINLINE MmNode *parse_link_slice(Parser *p, String text, int *consumed, int *txt_start, int *txt_end,
                              int close_rel) {
    int i = 0;
    int is_image = 0;
    int literal_alt = !p->dl->link_cm || p->nest_depth >= NEST_DEPTH_MAX;
    *txt_start = 0;
    *txt_end = 0;
    if (text.len > 0 && text.data[0] == '!') {
        is_image = 1; i += 1;
    }
    i += 1;
    int text_start = i;
    if (close_rel < text_start || close_rel >= text.len) return NULL;
    i = close_rel;
    if (text.data[i] != ']') return NULL;
    String link_text = str_slice(text, text_start, i - text_start);
    if (!is_image || !literal_alt) { *txt_start = text_start; *txt_end = i; }
    i += 1;

    int after = i;
    if (!p->dl->link_cm)
        while (after < text.len && text.data[after] == ' ') after += 1;

    if (after < text.len && text.data[after] == '[') {
        int j = after + 1;
        int id_start = j;
        j = ref_label_end(text, j, p->dl);
        if (j < text.len && text.data[j] == ']') {
            String ref_id = str_slice(text, id_start, j - id_start);
            int collapsed = ref_id.len == 0;
            if (collapsed) ref_id = link_text;
            if (collapsed && p->dl->link_cm && !cm_label_fits(link_text)) return NULL;
            MmNode *link = node_create(p->e, is_image ? MM_NODE_IMAGE : MM_NODE_LINK);
            if (link) {
                link->level = collapsed ? MM_REF_COLLAPSED : MM_REF_FULL;
                link->aux = (i16)(after - i < INT16_MAX ? after - i : INT16_MAX);
                emit_inline_link_fields(p, (String){0}, (String){0}, ref_id);
                if (is_image && literal_alt) set_image_alt(p, link_text);
                *consumed = j + 1;
                return link;
            }
        }
        // A malformed label leaves the first one free to be a shortcut.
    }

    if (i < text.len && text.data[i] == '(') {
        int k = i + 1;
        while (k < text.len && (text.data[k] == ' ' || text.data[k] == '\t' ||
                                (p->dl->link_cm && text.data[k] == '\n'))) k += 1;
        String url, title;
        if (scan_destination(text, k, 1, &url, &title, &k, p->dl, p->titles)) {
            MmNode *link = node_create(p->e, is_image ? MM_NODE_IMAGE : MM_NODE_LINK);
            if (link) {
                emit_inline_link_fields(p, url, title, (String){0});
                if (is_image && literal_alt) set_image_alt(p, link_text);
                *consumed = k + 1;
                return link;
            }
        }
        if (!p->dl->link_cm) return NULL;
    }

    if ((!is_image || p->dl->link_cm) &&
        find_any4(link_text.data, 0, link_text.len, '[', ']', '[', ']') < link_text.len) {
        if (!p->dl->link_cm) return NULL;
        for (isize k = 0; k < link_text.len; k += 1) {
            u8 c = link_text.data[k];
            if (c == '\\' && k + 1 < link_text.len &&
                p->dl->escapee[link_text.data[k + 1]]) { k += 1; continue; }
            if (c == '[' || c == ']') return NULL;
        }
    }
    if (p->dl->link_cm && !cm_label_fits(link_text)) return NULL;

    MmNode *link = node_create(p->e, is_image ? MM_NODE_IMAGE : MM_NODE_LINK);
    if (link) {
        link->level = MM_REF_SHORTCUT;
        emit_inline_link_fields(p, (String){0}, (String){0}, link_text);
        if (is_image && literal_alt) set_image_alt(p, link_text);
        *consumed = i;
        return link;
    }
    return NULL;
}

static MmNode *angle_node(Parser *p, const u8 *D, u32 off, u32 len) {

    String inside = {(u8 *)D + off + 1, (isize)(len - 2)};
    int is_email = str_find_char(inside, '@') >= 0 && str_find_char(inside, ':') < 0;
    MmNode *link = node_create(p->e, MM_NODE_LINK);
    if (!link) return NULL;
    String doc_inside = p_doc(p, inside);
    link->level = is_email ? MM_REF_AUTOLINK_EMAIL : MM_REF_AUTOLINK_URI;
    if (p->dl->table_cell) {
        emit_inline_link_field(p, MM_NODE_URL, inside, 0);
        emit_table_unescaped(p, off + 1, off + len - 1, MM_NODE_TEXT, MM_JOIN_NONE);
    } else {
        emit_link_fields(p->e, doc_inside, (String){0}, (String){0});
        emit_one(p->e, doc_inside, MM_NODE_TEXT, MM_JOIN_NONE);
    }
    node_close(p->e, link);
    return link;
}

static inline isize next_line_end(Parser *p, const u8 *D, isize s, isize e) {
    isize from = s;
    if (s >= p->nl_lo && s <= p->nl_hi) {
        if (e <= p->nl_hi) return e;
        if (p->nl_found) return p->nl_hi;
        from = p->nl_hi;
    } else {
        p->nl_lo = s;
    }
    isize at = (p->segs || !p->nl) ? find_any4(D, from, e, '\n', '\n', '\n', '\n')
                                   : bits_next(p->nl, from, e);
    p->nl_hi = at;
    p->nl_found = at < e;
    return at;
}

static void emit_text_lines(Parser *p, const u8 *D, isize ro, isize re) {
    BSTAT(text_runs, 1);
    if (!p->multiline) { BSTAT(text_single, 1); (void)D; emit_slice(p, ro, re, MM_JOIN_NONE); return; }
    if (!p->segs && p->nl) {
        // One segment can span several lines after a paragraph hop. Split on newlines, not segments.
        isize first = bits_next(p->nl, ro, re);
        BSTAT(text_first_repeat, first < re && first == p->first_nl);
        if (first >= re) { BSTAT(text_no_cut, 1); emit_slice(p, ro, re, MM_JOIN_NONE); return; }
        {
            Emit *e = p->e;
            isize cuts = 1 + bits_count(p->nl, first + 1, re);
            BSTAT(text_one_cut, cuts == 1);
            BSTAT(text_many_cuts, cuts > 1);
            BSTAT(text_cuts, cuts);
            BSTAT(text_cut_bytes, re - ro);
            isize count = cuts + (first > ro ? 1 : 0);
            MmNode *out = reserve_nodes(e, count);
            if (out) {
                isize at = 0;
                i32 index = (i32)e->n;
                i16 fact = text_aux(p, (u8)MM_NODE_TEXT);
                if (first > ro) {
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NONE,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + ro) - e->doc),
                                         .text_len = (u32)(first - ro)};
                }
                if (cuts == 1) {
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NL,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + first + 1) - e->doc),
                                         .text_len = (u32)(re - first - 1)};
                    e->n += at;
                    return;
                }
                isize i = first, word = first >> 6, word_end = (re + 63) >> 6;
                u64 pending = p->nl[word] & (~0ULL << (first & 63));
                for (;;) {
                    isize start = i + 1;
                    pending &= pending - 1;
                    while (!pending && ++word < word_end) pending = p->nl[word];
                    i = pending ? (word << 6) + __builtin_ctzll(pending) : re;
                    if (i > re) i = re;
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NL,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + start) - e->doc),
                                         .text_len = (u32)(i - start)};
                    if (i >= re) break;
                }
                e->n += at;
                return;
            }
        }
    }
    isize start = ro;
    u8 join = MM_JOIN_NONE;
    for (;;) {
        isize i = next_line_end(p, D, start, re);
        if (i >= re) break;
        if (i > start) emit_slice(p, start, i, join);
        else if (join != MM_JOIN_NONE) emit_one(p->e, (String){0}, MM_NODE_TEXT, join);
        join = MM_JOIN_NL;
        start = i + 1;
    }
    if (re > start) emit_slice(p, start, re, join);
    else if (join != MM_JOIN_NONE) emit_one(p->e, (String){0}, MM_NODE_TEXT, join);
}

static __attribute__((noinline)) void emit_text_breaks(Parser *p, const u8 *D, isize ro, isize re) {
    isize start = ro;
    for (isize i = start + 1; i < re; i += 1) {
        if (D[i] != '\n') continue;
        isize line_end = i;
        isize sp = 0;
        while (start + sp < line_end && D[line_end - 1 - sp] == ' ') sp += 1;
        if (sp < 2) continue;
        emit_text_lines(p, D, start, line_end - sp + 1);
        MmNode *br = node_create(p->e, MM_NODE_HARD_BREAK);
        if (!br) break;
        start = i;
        i = start;
    }
    emit_text_lines(p, D, start, re);
}

static void emit_html_inline(Parser *p, const u8 *D, isize ro, isize re) {
    u8 join = MM_JOIN_NONE;
    for (isize s = ro;;) {
        isize e = p->multiline ? next_line_end(p, D, s, re) : re;
        if (e > s) emit_slice_as(p, s, e, (u8)MM_NODE_HTML_INLINE, join);
        else emit_one(p->e, (String){0}, MM_NODE_HTML_INLINE, join);
        if (e >= re) return;
        join = MM_JOIN_NL;
        s = e + 1;
    }
}

static inline __attribute__((always_inline)) void emit_text_run(Parser *p, const u8 *D, isize ro, isize re) {
    if (p->allow_break) emit_text_breaks(p, D, ro, re);
    else emit_text_lines(p, D, ro, re);
}

static isize brace_close_match(Parser *p, const u8 *D, Token *tk, isize n,
                               isize i, isize end, u32 mask, int budget);

static int curly_close_ahead(const Parser *p, Token *tk, isize i) {
    if (p->brace_fuel && *p->brace_fuel <= 0) return 0;
    if (!p->tk_end) return 1;
    u32 known = tk[i].match;
    if (known) return known != TM_NONE;
    Token *x = tk + i + 1;
    while (x < p->tk_end && x->kind != (u8)TOK_CURLY_CLOSE) x += 1;
    int found = x < p->tk_end;
    for (Token *o = tk + i; o < x; o += 1)
        if (o->kind == (u8)TOK_CURLY_OPEN) o->match = found ? (u32)(x - o) : TM_NONE;
    return found;
}

// Only cache matches independent of the caller's end bound and brace context.
// Openers above tainted were pushed after the last context-dependent token.
static isize bracket_close(Parser *p, const u8 *D, Token *tk, isize n,
                           isize i, isize end, u32 mask, int budget, int in_brace) {
    int plain = p == NULL;
    isize base = tk[i].kind == (u8)TOK_BANG ? i + 1 : i;
    if (base >= n) return n;
    u32 known = tk[base].match;
    if (known) {
        if (!(known & TM_NONE)) {
            isize c = base + (isize)known;
            return c < n && (isize)tk[c].off < end ? c : n;
        }
        isize stop = base + (isize)(known & ~TM_NONE);
        if (stop >= n || (isize)tk[stop].off >= end) return n;
    }
    int record = 1;      // cleared when a stored answer does not cover `end`
    int depth = 0;       // nesting, once the stack is abandoned
    int braced = 0;      // met a live '{': charge the remaining scan to the brace budget
    isize top = base, tainted = -1, crossed = -1;
    tk[base].match = 0;
    isize j = base + 1;
    for (; j < n && (isize)tk[j].off < end; j += 1) {
        Token t = tk[j];
        if (braced && p->brace_fuel) *p->brace_fuel -= 1;
        if (t.kind == (u8)TOK_CODE) {
            if (t.flags & TOKF_ESCAPED) continue;
            isize c = code_span_match(tk, n, j);
            if (c < n) {
                if ((isize)tk[c].off < end) j = c;
                else {
                    tainted = top;
                    if (plain) j = c;
                }
            }
        } else if (t.kind == (u8)TOK_AUTOLINK || t.kind == (u8)TOK_HTML_INLINE) {
            isize e = (isize)t.off + (isize)t.len;
            while (j + 1 < n && (isize)tk[j + 1].off + (isize)tk[j + 1].len <= e) j += 1;
            if (j + 1 < n && (isize)tk[j + 1].off < e) {
                tainted = top;
                if (!plain) while (j + 1 < n && (isize)tk[j + 1].off < e) j += 1;
            }
        } else if (t.kind >= (u8)TOK_WIKI) {
            j = cover_last(tk, n, j);
        } else if (t.kind == (u8)TOK_CURLY_CLOSE) {
            if (in_brace) break;
            // A miss past '}' is also a miss inside a brace. A match past
            // it cannot be reused there, since the brace would end first.
            crossed = top;
        } else if (t.kind == (u8)TOK_CURLY_OPEN) {
            if (!plain && p->brace_fuel && *p->brace_fuel <= 0) continue;
            if (!plain && !curly_close_ahead(p, tk, j)) continue;
            tainted = top;
            if (plain) continue;
            braced = 1;
            if (budget > 0) {
                isize line_end = next_line_end(p, D, t.off, end);
                int saved_no_link = p->no_inner_link;
                p->no_inner_link = 1; // the brace would be inside this link's label
                isize c = brace_close_match(p, D, tk, n, j, line_end, mask, budget);
                p->no_inner_link = saved_no_link;
                if (c < n) j = c;
            }
        } else if (t.kind == (u8)TOK_LINK_OPEN) {
            if (record) {
                u32 m = tk[j].match;
                if (m && !(m & TM_NONE)) {
                    isize c = j + (isize)m;
                    if (c < n && (isize)tk[c].off < end) { j = c; continue; }
                    record = 0;
                } else if (m) {
                    isize stop = j + (isize)(m & ~TM_NONE);
                    if (stop >= n || (isize)tk[stop].off >= end) { j = stop; break; }
                    record = 0;
                }
                if (record) {
                    tk[j].match = (u32)(j - top);
                    top = j;
                    continue;
                }
                for (isize e = top; e != base;) {
                    isize parent = e - (isize)tk[e].match;
                    tk[e].match = 0;
                    e = parent;
                    depth += 1;
                }
            }
            depth += 1;
        } else if (t.kind == (u8)TOK_LINK_CLOSE) {
            if (!record) {
                if (depth == 0) return j;
                depth -= 1;
            } else if (top == base) {
                tk[base].match = base > tainted && base > crossed ? (u32)(j - base) : 0;
                return j;
            } else {
                isize parent = top - (isize)tk[top].match;
                tk[top].match = top > tainted && top > crossed ? (u32)(j - top) : 0;
                top = parent;
            }
        }
    }
    if (j < n && (isize)tk[j].off < end) tainted = top; // stopped at an owning '}'
    if (record) {
        for (isize e = top;;) {
            isize parent = e - (isize)tk[e].match;
            tk[e].match = e > tainted ? TM_NONE | (u32)(j - e) : 0;
            if (e == base) break;
            e = parent;
        }
    }
    return n;
}

static isize brace_link_end(Parser *p, const u8 *D, Token *tk, isize i,
                            isize close, isize end) {
    isize a = (isize)tk[close].off + 1;
    isize after = a;
    while (after < end && D[after] == ' ') after += 1;
    if (after < end && D[after] == '[') {
        String label = {(u8 *)D + after + 1, end - after - 1};
        int c = ref_label_end(label, 0, p->dl);
        if (c < label.len) return after + c + 2;
    }
    if (a < end && D[a] == '(') {
        String body = {(u8 *)D + a + 1, end - a - 1};
        String url, title;
        int used = 0;
        while (used < body.len && (body.data[used] == ' ' || body.data[used] == '\t')) used += 1;
        return scan_destination(body, used, 1, &url, &title, &used, p->dl, p->titles) ? a + used + 2 : -1;
    }
    if (tk[i].kind != (u8)TOK_BANG) {
        isize start = (isize)tk[i].off + 1;
        if (find_any4(D, start, (isize)tk[close].off, '[', ']', '[', ']') < (isize)tk[close].off) return -1;
    }
    return a;
}

static isize brace_close_match(Parser *p, const u8 *D, Token *tk, isize n,
                               isize i, isize end, u32 mask, int budget) {
    if (!curly_close_ahead(p, tk, i)) return n;
    u32 cap = tk[i].off + BRACE_SPAN_MAX + 2;
    if ((u32)end > cap) end = cap;
    int depth = 1;
    for (isize j = i + 1; j < n && (isize)tk[j].off < end; j += 1) {
        Token t = tk[j];
        if (p->brace_fuel && (*p->brace_fuel -= 1) <= 0) return n;
        if (t.kind == (u8)TOK_CODE && !(t.flags & TOKF_ESCAPED)) {
            isize c = code_span_match(tk, n, j);
            if (c < n && (isize)tk[c].off < end) j = c;
        } else if (t.kind == (u8)TOK_AUTOLINK || t.kind == (u8)TOK_HTML_INLINE) {
            isize e = (isize)t.off + (isize)t.len;
            if (e > end) return n;
            while (j + 1 < n && (isize)tk[j + 1].off < e) j += 1;
        } else if (t.kind >= (u8)TOK_WIKI) {
            j = cover_last(tk, n, j);
        } else if ((mask & IM_LINK) && budget > 0 &&
                   (t.kind == (u8)TOK_BANG || (t.kind == (u8)TOK_LINK_OPEN && !p->no_inner_link))) {
            isize c = bracket_close(p, D, tk, n, j, end, mask, budget - depth, 1);
            if (c < n) {
                isize e = brace_link_end(p, D, tk, j, c, end);
                if (e >= 0) {
                    while (j + 1 < n && (isize)tk[j + 1].off < e) j += 1;
                }
            }
        } else if (t.kind == (u8)TOK_CURLY_OPEN) {
            depth += 1;
            if (depth > budget) return n;
        } else if (t.kind == (u8)TOK_CURLY_CLOSE) {
            depth -= 1;
            if (depth == 0) return j;
        }
    }
    return n;
}

static int brace_span_at(Parser *p, InlineTokens g, isize i, u32 mask,
                         isize *seam, isize *close_tok, String *inner) {
    const u8 *D = g.D;
    Token *tk = g.t;
    isize n = g.n;
    if (p->nest_depth >= NEST_DEPTH_MAX) return 0;
    isize s = *seam;
    while (s < n && (s <= i || !(tk[s].flags & TOKF_SEAM))) s += 1;
    *seam = s;
    isize lend = s < n ? (isize)tk[s].off : g.end;
    u32 cap = tk[i].off + BRACE_SPAN_MAX + 2;
    if ((u32)lend > cap) lend = cap;
    lend = next_line_end(p, D, tk[i].off, lend);
    isize j = brace_close_match(p, D, tk, n, i, lend, mask, NEST_DEPTH_MAX - p->nest_depth);
    if (j >= n) return 0;

    isize istart = (isize)tk[i].off + 1;
    isize ilen = (isize)tk[j].off - istart;
    if (ilen > BRACE_SPAN_MAX) return 0;
    String s_doc = ilen ? p_doc(p, (String){(u8 *)D + istart, ilen})
                       : p_doc(p, (String){(u8 *)D + tk[i].off, 1});
    if (!ilen && s_doc.data) { s_doc.data += 1; s_doc.len = 0; }
    if (s_doc.len != ilen) return 0;
    *close_tok = j;
    *inner = s_doc;
    return 1;
}

static inline void emphasis_to_text(Parser *p, MmNode *node, u32 off, int len) {
    if (!node) return;
    node->type = MM_NODE_TEXT;
    node->level = MM_JOIN_NONE;
    String text = len ? p_doc(p, (String){(u8 *)p->gd + off, len}) : (String){0};
    node_set_text(p->e, node, text);
    node->skip = (i32)(node_index(p->arena, node) + 1);
}

static void flatten_alt_range(Emit *e, isize r, isize end, isize *write) {
    MmNode *nodes = (MmNode *)e->a->base;
    isize w = *write;
    isize literal_end = 0; // inside a code span's chunks until this index
    while (r < end) {
        MmNode nd = nodes[r];
        switch (nd.type) {
        case MM_NODE_WIKILINK:
            // Without display children, the target stands in for them.
            if (nodes[r + 1].skip == nd.skip) nodes[r + 1].type = (u8)MM_NODE_LITERAL_TEXT;
            r += 1;
            break;
        case MM_NODE_LINK:
        case MM_NODE_IMAGE:
            if (mm_ref_needs_lookup(nd.level)) {
                // Keep unresolved references intact: only the consumer knows which labels exist.
                isize parent = w++, stop = nd.skip;
                nodes[parent] = nd;
                r += 1;
                while (r < stop && (nodes[r].type == MM_NODE_URL ||
                       nodes[r].type == MM_NODE_TITLE || nodes[r].type == MM_NODE_LABEL)) {
                    isize field_end = nodes[r].skip, delta = r - w;
                    while (r < field_end) {
                        nd = nodes[r++];
                        nd.skip -= (i32)delta;
                        nodes[w++] = nd;
                    }
                }
                flatten_alt_range(e, r, stop, &w);
                nodes[parent].skip = (i32)w;
                r = stop;
            } else r += 1;
            break;
        case MM_NODE_TEXT:
        case MM_NODE_LITERAL_TEXT:
        case MM_NODE_HTML_INLINE:
            if (nd.type == (u8)MM_NODE_HTML_INLINE || r < literal_end) nd.type = (u8)MM_NODE_LITERAL_TEXT;
            nd.skip = (i32)(w + 1);
            nodes[w] = nd;
            w += 1;
            r += 1;
            break;
        case MM_NODE_MATH:
        case MM_NODE_CODE_SPAN:
            literal_end = nd.skip;
            r += 1;
            break;
        case MM_NODE_URL:
        case MM_NODE_TITLE:
        case MM_NODE_LABEL:
            r = nd.skip;
            break;
        default:
            r += 1;
            break;
        }
    }
    *write = w;
}

static void flatten_alt(Emit *e, MmNode *image) {
    MmNode *nodes = (MmNode *)e->a->base;
    isize r = node_index(e->a, image) + 1;
    while (r < image->skip && (nodes[r].type == MM_NODE_URL || nodes[r].type == MM_NODE_TITLE ||
                               nodes[r].type == MM_NODE_LABEL)) r = nodes[r].skip;
    isize w = r;
    flatten_alt_range(e, r, image->skip, &w);
    image->skip = (i32)w;
    e->n = w;
    e->a->ptr = (u8 *)(nodes + w);
}

#if defined(__aarch64__) && !defined(__wasm__)
static __attribute__((aligned(16))) void resolve_tokens(Parser *p, MmNode *out, InlineTokens g, u32 mask);
#else
static void resolve_tokens(Parser *p, MmNode *out, InlineTokens g, u32 mask);
#endif

static int resolve_link_label(Parser *p, MmNode *link, InlineTokens parent,
                              isize start, isize end, u32 mask, Token *tokens, isize capacity) {
    Parser child = *p;
    if (link->type == (u8)MM_NODE_IMAGE) {
        child.nest_depth += 1;
    } else {
        child.no_inner_link = 1;
        isize bang = find_any4(parent.D, start, end, '!', '!', '!', '!');
        int has_image = 0;
        while (bang < end) {
            if (bang + 1 < end && parent.D[bang + 1] == '[') { has_image = 1; break; }
            bang = find_any4(parent.D, bang + 1, end, '!', '!', '!', '!');
        }
        if (!has_image) mask &= ~(u32)IM_LINK;
        mask &= ~(u32)IM_WIKI;
    }
    Arena *scratch = p->scratch;
    u8 *mark = scratch->ptr;
    String store = {(u8 *)parent.D, parent.dlen};
    // The parent skips the whole link. Reuse its consumed tokens, but rescan
    // because the label boundary and enabled syntax can change tokenization.
    isize count = tokens ? scan_inline_into(store, start, end - start, parent.sp, tokens, 0,
                                            mask, p->dl, 0, 0, capacity) : -1;
    if (count < 0) {
        tokens = arena_alloc_array_nozero(scratch, end - start, (isize)sizeof(Token));
        if (!tokens) return 0;
        count = scan_inline(store, start, end - start, parent.sp, tokens, 0, mask, p->dl, 0, 0);
    }
    child.tk_end = tokens + count;
    InlineTokens label = {parent.D, start, end, tokens, count, parent.dlen, parent.sp};
    resolve_tokens(&child, link, label, mask);
    scratch->ptr = mark;
    return !scratch->oom && !p->arena->oom;
}

static void resolve_wiki(Parser *p, InlineTokens g, Token t, u32 mask) {
    int embed = g.D[t.off] == '!';
    isize start = (isize)t.off + 2 + embed, end = (isize)t.off + t.len - 2;
    MmNode *node = node_create(p->e, MM_NODE_WIKILINK);
    if (!node) return;
    node->level = (u8)embed;
    String inner = p_doc(p, (String){(u8 *)g.D + start, end - start});
    node_set_text(p->e, node, inner);
    isize pipe = find_any4(g.D, start, end, '|', '|', '|', '|');
    // Every pipe a cell still holds is escaped, and the backslash is table syntax.
    inner.len = pipe - start - (p->dl->table_cell && pipe < end);
    emit_link_field(p->e, MM_NODE_URL, inner, 0);
    if (pipe == end) emit_one(p->e, inner, MM_NODE_LITERAL_TEXT, MM_JOIN_NONE);
    else if (pipe + 1 < end) resolve_link_label(p, node, g, pipe + 1, end, mask, NULL, 0);
    node_close(p->e, node);
}

#if defined(__aarch64__) && !defined(__wasm__)
static __attribute__((aligned(16))) void resolve_tokens(Parser *p, MmNode *out, InlineTokens g, u32 mask) {
#else
static void resolve_tokens(Parser *p, MmNode *out, InlineTokens g, u32 mask) {
#endif
    if (!out) return;
    const u8 *D = g.D;
    Token *tk = g.t;
    isize n = g.n;

    enum { EMPH_MAX = 32 };
    struct { MmNode *node; u8 ch; int count; u8 run_mod3; u8 both; u32 off; } open[EMPH_MAX];
    int depth = 0;
#define EMPH_RUNS (p->dl->emph_runs_cm)
    isize closer[2] = {0, 0};
    LinkProbe inline_probe = {0}, ref_probe = {0};
    AngleMisses misses = {0};
    isize wiki = 0;

    isize ts = g.start;
    isize seam = p->multiline ? 0 : n;
#define EMIT_TO(X) do { isize _x = (X); if (_x > ts) { emit_text_run(p, D, ts, _x); ts = _x; } } while (0)
    // Tags containing backticks also have interior tokens. Skip them when the tag wins.
#define SKIP_COVERED(ENDOFF) do { \
        u32 _e = (u32)(ENDOFF); \
        i += 1; \
        while (i < n && tk[i].off < _e) i += 1; \
        ts = (isize)_e; \
    } while (0)

    for (isize i = 0; i < n;) {
        Token t = tk[i];
        switch (t.kind) {
        case TOK_SEAM:
            if (t.len > 1) {
                EMIT_TO(t.off + 1);
                ts = (isize)t.off + t.len;
            }
            i += 1;
            break;
        case TOK_ESCAPE:
            EMIT_TO(t.off);
            ts = (isize)t.off + 1;
            i += 1;
            break;
        case TOK_RAW_AMP: {
            EMIT_TO(t.off);
            MmNode *raw = node_create(p->e, MM_NODE_LITERAL_TEXT);
            node_set_text(p->e, raw, p_doc(p, (String){(u8 *)D + t.off, 1}));
            ts = (isize)t.off + 1;
            i += 1;
            break;
        }
        case TOK_BREAK: {
            EMIT_TO(t.off);
            node_create(p->e, MM_NODE_HARD_BREAK);
            ts = (isize)t.off + t.len;
            i += 1;
            break;
        }
        case TOK_CODE: {
            isize j = (t.flags & TOKF_ESCAPED) ? n : code_span_match(tk, n, i);
            if (j < n) {
                BSTAT(code_spans, 1);
                BSTAT(code_inner_tokens, j - i - 1);
                EMIT_TO(t.off);
                isize cs = (isize)(t.off + t.len);
                isize ce = (isize)tk[j].off;
                String span = {(u8 *)D + cs, ce - cs};
                int sp0 = span.len >= 2 && (span.data[0] == ' ' || span.data[0] == '\n');
                int sp1 = span.len >= 2 && (span.data[span.len - 1] == ' ' ||
                                            span.data[span.len - 1] == '\n');
                if (sp0 && sp1 && p->dl->code_span_all_sp) {
                    isize q = 0;
                    while (q < span.len && (span.data[q] == ' ' || span.data[q] == '\n')) q += 1;
                    if (q >= span.len) sp0 = sp1 = 0;
                }
                if (sp0 && sp1) span = str_slice(span, 1, span.len - 2);
                MmNode *cspan = node_create(p->e, MM_NODE_CODE_SPAN);
                if (cspan) {
                    isize sbase = span.data - (const u8 *)D;
                    isize chunk_start = 0;
                    u8 join = MM_JOIN_NONE;
                    for (isize b = 0; b <= span.len; b += 1) {
                        b = p->multiline ? next_line_end(p, D, sbase + b, sbase + span.len) - sbase : span.len;
                        if (b > chunk_start) {
                            if (p->dl->table_cell)
                                emit_table_unescaped(p, sbase + chunk_start, sbase + b, MM_NODE_TEXT, join);
                            else
                                emit_slice(p, sbase + chunk_start, sbase + b, join);
                        } else if (join != MM_JOIN_NONE) {
                            emit_one(p->e, (String){0}, MM_NODE_TEXT, join);
                        }
                        chunk_start = b + 1;
                        join = MM_JOIN_SPACE;
                    }
                    node_close(p->e, cspan);
                }
                ts = (isize)tk[j].off + tk[j].len;
                i = j + 1;
            } else {
                i += 1;
            }
            break;
        }
        case TOK_AUTOLINK: {
            EMIT_TO(t.off);
            angle_node(p, D, t.off, t.len);
            SKIP_COVERED(t.off + t.len);
            break;
        }
        case TOK_HTML_INLINE: {
            EMIT_TO(t.off);
            isize pipe;
            if (p->dl->table_cell &&
                table_pipe_escape(D, t.off, t.off + t.len, &pipe)) {
                MmNode *html = node_create(p->e, MM_NODE_HTML_INLINE);
                if (html) {
                    emit_table_unescaped(p, t.off, t.off + t.len,
                                         (u8)MM_NODE_TEXT, MM_JOIN_NONE);
                    node_close(p->e, html);
                }
            } else {
                emit_html_inline(p, D, t.off, t.off + t.len);
            }
            SKIP_COVERED(t.off + t.len);
            break;
        }
        case TOK_ANGLE_OPEN: {
            u8 akind = 0;
            isize alen = scan_angle(D, t.off, g.end, &akind, p->dl->angle_cm, &misses);
            if (alen > 0) {
                EMIT_TO(t.off);
                if (akind == (u8)TOK_HTML_INLINE) {
                    emit_html_inline(p, D, t.off, t.off + alen);
                } else {
                    angle_node(p, D, t.off, (u32)alen);
                }
                SKIP_COVERED(t.off + (u32)alen);
            } else {
                i += 1;
            }
            break;
        }
        case TOK_BANG:
        case TOK_LINK_OPEN: {
            if (p->no_inner_link && t.kind == (u8)TOK_LINK_OPEN) {
                i += 1;
                break;
            }
            // On the zero-copy path a link must not consume a stripped container prefix.
            while (seam < n && (seam <= i || !(tk[seam].flags & TOKF_SEAM))) seam += 1;
            isize lend = seam < n ? (isize)tk[seam].off : g.end;
            String sub = {(u8 *)D + t.off, lend - t.off};
            int consumed = 0, txt_s = 0, txt_e = 0;
            // Flush before allocating the link to preserve preorder.
            EMIT_TO(t.off);
            isize close_tok = (mask & IM_CURLY)
                ? bracket_close(p, D, tk, n, i, lend, mask, NEST_DEPTH_MAX - p->nest_depth, 0)
                : link_close_match(tk, n, i, lend);
            if (close_tok == n) {
                i += 1;
                break;
            }
            if (mask & IM_WIKI) {
                // Links do not nest, so a wikilink in the text wins.
                if (t.kind == (u8)TOK_LINK_OPEN) {
                    if (wiki <= i) wiki = wiki_next(tk, n, i + 1);
                    if (wiki < close_tok) { i += 1; break; }
                }
                // Nor may one that follows be read as this link's label.
                if (close_tok + 1 < n && tk[close_tok + 1].kind == (u8)TOK_WIKI &&
                    D[tk[close_tok].off + 1] != '(') {
                    lend = tk[close_tok + 1].off;
                    sub.len = lend - t.off;
                }
            }
            if (t.kind == (u8)TOK_LINK_OPEN && close_tok > i + 2) {
                if ((p->dl->link_cm && has_inner_link(D, tk, n, i, close_tok, p->dl, 0, &inline_probe, p->titles)) ||
                    (ref_suffix_end(D, (isize)tk[close_tok].off + 1, lend, p->dl) &&
                      has_inner_link(D, tk, n, i, close_tok, p->dl, 1, &ref_probe, p->titles))) {
                    i += 1;
                    break;
                }
            }
            int close_rel = (int)(tk[close_tok].off - t.off);
            MmNode *link = parse_link_slice(p, sub, &consumed, &txt_s, &txt_e, close_rel);
            if (link) {
                if (txt_e > txt_s) {
                    isize a_off = (isize)(t.off + (u32)txt_s);
                    isize b_off = (isize)(t.off + (u32)txt_e);
                    BSTAT(link_labels, 1);
                    isize label_tok = i + (t.kind == (u8)TOK_BANG ? 2 : 1);
                    if (close_tok == label_tok) {
                        BSTAT(link_plain, 1);
                        BSTAT(link_plain_bytes, b_off - a_off);
                        emit_text_run(p, D, a_off, b_off);
                    } else {
                        if (!resolve_link_label(p, link, g, a_off, b_off, mask,
                                                tk + i, close_tok - i + 1)) return;
                    }
                }
                node_close(p->e, link);
                if (link->type == (u8)MM_NODE_IMAGE && txt_e > txt_s) flatten_alt(p->e, link);
                SKIP_COVERED(t.off + (u32)consumed);
            } else {
                i += 1;
            }
            break;
        }
        case TOK_EMPH:
        case TOK_STRONG: {
            u8 c = D[t.off];
            int count = (int)t.len;
            int both = (t.flags & TOKF_CAN_OPEN) && (t.flags & TOKF_CAN_CLOSE);
            int match = -1;
            if (t.flags & TOKF_CAN_CLOSE) {
                for (int k = depth - 1; k >= 0; k -= 1) {
                    if (open[k].ch != c || open[k].count > count) continue;
                    if ((both || open[k].both) &&
                        (open[k].run_mod3 + count) % 3 == 0 &&
                        !(open[k].run_mod3 == 0 && count % 3 == 0)) continue;
                    match = k;
                    break;
                }
            }
            int cclose = match >= 0;
            if (cclose && (t.flags & TOKF_WORD_CLOSE)) {
                for (isize k = (isize)open[match].off; k < (isize)t.off; k += 1) {
                    if (char_is_space(D[k])) {
                        cclose = 0;
                        break;
                    }
                }
            }
            int copen = (t.flags & TOKF_CAN_OPEN) != 0;
            if (copen && !cclose) {
                int wm = c == '_';
                isize j = closer[wm];
                while (j < n && (j <= i ||
                       !((tk[j].kind == (u8)TOK_EMPH || tk[j].kind == (u8)TOK_STRONG) &&
                         (tk[j].flags & TOKF_CAN_CLOSE) && D[tk[j].off] == c))) j += 1;
                closer[wm] = j;
                if (j >= n) {
                    copen = 0;
                } else if (t.flags & TOKF_WORD_OPEN) {
                    for (isize k = (isize)(t.off + t.len); k < (isize)tk[j].off; k += 1) {
                        if (char_is_space(D[k])) {
                            copen = 0;
                            break;
                        }
                    }
                }
            }
            if (cclose) {
                EMIT_TO(t.off);
                while (depth - 1 > match) {
                    depth -= 1;
                    emphasis_to_text(p, open[depth].node, open[depth].off, open[depth].count);
                }
                int remaining = count;
                int was_depth = depth;
                if (EMPH_RUNS) {
                    // CommonMark takes two adjacent delimiters from the same run, never from separate runs.
                    while (remaining > 0 && depth > 0 && open[depth - 1].ch == c) {
                        int run = 1;
                        while (depth - run - 1 >= 0 && open[depth - run - 1].ch == c &&
                               open[depth - run].off == open[depth - run - 1].off + 1) run += 1;
                        if (remaining >= 2 && run >= 2) {
                            MmNode *inner = open[depth - 1].node;
                            if (inner) inner->type = (u8)MM_NODE_STRONG;
                            open[depth - 2].count = 0;
                            remaining -= 2;
                            depth -= 2;
                        } else {
                            remaining -= 1;
                            depth -= 1;
                        }
                    }
                    while (was_depth > depth) {
                        was_depth -= 1;
                        node_close(p->e, open[was_depth].node);
                        if (open[was_depth].count == 0)
                            emphasis_to_text(p, open[was_depth].node, 0, 0);
                    }
                } else {
                    while (remaining > 0 && depth > 0 && open[depth - 1].ch == c && open[depth - 1].count <= remaining) {
                        remaining -= open[depth - 1].count;
                        depth -= 1;
                    }
                    while (was_depth > depth) {
                        was_depth -= 1;
                        node_close(p->e, open[was_depth].node);
                    }
                }
                ts = (isize)t.off + (count - remaining);
                i += 1;
            } else if (copen && !EMPH_RUNS && count <= 3 && depth + 2 <= EMPH_MAX) {
                EMIT_TO(t.off);
                ts = (isize)t.off + count;
                // The rule of three uses the original run length even after splitting.
                if (count >= 2) {
                    MmNode *st = node_create(p->e, MM_NODE_STRONG);
                    if (st) {
                        st->level = c;
                        open[depth].node = st;
                        open[depth].ch = c;
                        open[depth].count = 2;
                        open[depth].run_mod3 = (u8)(count % 3);
                        open[depth].both = (u8)both;
                        open[depth].off = t.off;
                        depth += 1;
                    }
                }
                if (count != 2) {
                    MmNode *em = node_create(p->e, MM_NODE_EMPH);
                    if (em) {
                        em->level = c;
                        open[depth].node = em;
                        open[depth].ch = c;
                        open[depth].count = 1;
                        open[depth].run_mod3 = (u8)(count % 3);
                        open[depth].both = (u8)both;
                        open[depth].off = t.off;
                        depth += 1;
                    }
                }
                i += 1;
            } else if (copen && EMPH_RUNS && depth < EMPH_MAX) {
                if (c == '*' && count == 2 && t.flags == TOKF_CAN_OPEN &&
                    depth <= EMPH_MAX - 2 && i + 1 < n) {
                    Token end = tk[i + 1];
                    if (end.kind == TOK_STRONG && end.len == 2 &&
                        end.flags == TOKF_CAN_CLOSE && D[end.off] == '*') {
                        EMIT_TO(t.off);
                        MmNode *pair = reserve_nodes(p->e, 2);
                        if (!pair) return;
                        pair[0] = (MmNode){.type = MM_NODE_TEXT, .skip = (i32)(p->e->n + 1)};
                        pair[1] = (MmNode){.type = MM_NODE_STRONG, .level = '*'};
                        p->e->n += 2;
                        emit_text_run(p, D, (isize)t.off + 2, end.off);
                        node_close(p->e, pair + 1);
                        ts = (isize)end.off + 2;
                        i += 2;
                        break;
                    }
                }
                EMIT_TO(t.off);
                int room = EMPH_MAX - depth;
                int push = count <= room ? count : room;
                EMIT_TO((isize)t.off + (count - push));
                ts = (isize)t.off + count;
                for (int q = count - push; q < count; q += 1) {
                    MmNode *em = node_create(p->e, MM_NODE_EMPH);
                    if (!em) break;
                    em->level = c;
                    open[depth].node = em;
                    open[depth].ch = c;
                    open[depth].count = 1;
                    open[depth].run_mod3 = (u8)(count % 3);
                    open[depth].both = (u8)both;
                    open[depth].off = t.off + (u32)q;
                    depth += 1;
                }
                i += 1;
            } else {
                i += 1;
            }
            break;
        }
        case TOK_WIKI:
            EMIT_TO(t.off);
            resolve_wiki(p, g, t, mask);
            SKIP_COVERED(t.off + t.len);
            break;
        case TOK_MATH_CONT:
            if (ts != (isize)t.off) { i += 1; break; }
            __attribute__((fallthrough));
        case TOK_MATH: {
            EMIT_TO(t.off);
            int display = D[t.off + 1] == '$';
            MmNode *math = node_create(p->e, MM_NODE_MATH);
            if (!math) return;
            math->level = (u8)display;
            emit_text_lines(p, D, (isize)t.off + 1 + display, (isize)t.off + t.len - 1 - display);
            node_close(p->e, math);
            SKIP_COVERED(t.off + t.len);
            break;
        }
        case TOK_CURLY_OPEN: {
            isize j = 0;
            String inner = {0};
            if (brace_span_at(p, g, i, mask, &seam, &j, &inner)) {
                EMIT_TO(t.off);
                MmNode *span = node_create(p->e, MM_NODE_BRACE_SPAN);
                node_set_text(p->e, span, inner);
                if (span && !inner.len) span->text_off = (u32)(inner.data - p->doc);
                InlineTokens child = {D, (isize)t.off + 1, (isize)tk[j].off, g.t + i + 1, j - i - 1, g.dlen, g.sp};
                p->nest_depth += 1;
                resolve_tokens(p, span, child, mask);
                p->nest_depth -= 1;
                node_close(p->e, span);
                ts = (isize)tk[j].off + 1;
                i = j + 1;
            } else {
                i += 1;
            }
            break;
        }
        default: i += 1; break;
        }
    }
    EMIT_TO(g.end);
    while (depth > 0) {
        depth -= 1;
        emphasis_to_text(p, open[depth].node, open[depth].off, open[depth].count);
    }
#undef EMIT_TO
#undef SKIP_COVERED
#undef EMPH_RUNS
}

enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 32 };

typedef struct {
    u8 kind;
    u8 blank_pending;
    u8 partial_indent; // C_ITEM: minimum 1-3-space continuation; 4 disables it
    u8 indent;         // C_ITEM, CM only: exact logical continuation indentation
    u8 empty_blank_break; // CM empty item: unindented blank forbids continuation
    MmNode *node;
} Container;

// Keep off on a partially consumed tab until its remaining columns are used.
typedef struct { isize off; isize column; u8 partial_tab; } IndentCursor;

static __attribute__((noinline)) void cm_cursor_bytes(
        IndentCursor *c, const u8 *d, isize e, isize n) {
    while (n-- > 0 && c->off < e) {
        if (c->partial_tab) { c->column += c->partial_tab; c->partial_tab = 0; c->off += 1; continue; }
        c->column += d[c->off] == '\t' ? 4 - (c->column & 3) : 1;
        c->off += 1;
    }
}

static __attribute__((noinline)) int cm_cursor_columns(
        IndentCursor *c, const u8 *d, isize e, isize n) {
    while (n > 0) {
        if (c->partial_tab) {
            isize take = n < c->partial_tab ? n : c->partial_tab;
            c->column += take; c->partial_tab = (u8)(c->partial_tab - take); n -= take;
            if (!c->partial_tab) c->off += 1;
        } else {
            if (c->off >= e || (d[c->off] != ' ' && d[c->off] != '\t')) return 0;
            if (d[c->off] == ' ') {
                isize take = 1;
                while (take < n && c->off + take < e && d[c->off + take] == ' ') take += 1;
                c->off += take; c->column += take; n -= take;
            } else {
                isize width = 4 - (c->column & 3);
                if (n < width) { c->column += n; c->partial_tab = (u8)(width - n); return 1; }
                c->off += 1; c->column += width; n -= width;
            }
        }
    }
    return 1;
}

static __attribute__((noinline)) void cm_cursor_indent(
        IndentCursor *c, const u8 *d, isize e) {
    if (c->partial_tab) {
        c->column += c->partial_tab;
        c->partial_tab = 0;
        c->off += 1;
    }
    for (;;) {
        isize s = c->off;
        while (c->off < e && d[c->off] == ' ') c->off += 1;
        c->column += c->off - s;
        if (c->off >= e || d[c->off] != '\t') break;
        c->column += 4 - (c->column & 3);
        c->off += 1;
    }
}

static __attribute__((noinline)) int scan_quote_cm_tab(
        IndentCursor *c, const u8 *d, isize e) {
    IndentCursor q = *c;
    for (;;) {
        if (q.off >= e) return 0;
        if (q.partial_tab) {
            q.column += q.partial_tab;
            q.partial_tab = 0;
        } else if (d[q.off] == '>') {
            break;
        } else if (d[q.off] == ' ') {
            q.column++;
        } else if (d[q.off] == '\t') {
            q.column += 4 - (q.column & 3);
        } else {
            return 0;
        }
        if (q.column - c->column > 3) return 0;
        q.off++;
    }

    q.off += 1;
    q.column += 1;
    if (q.off < e && (d[q.off] == ' ' || d[q.off] == '\t'))
        (void)cm_cursor_columns(&q, d, e, 1);
    *c = q;
    return 1;
}

static MM_WASM_NOINLINE inline int scan_quote_cm(IndentCursor *c, const u8 *d, isize e) {
    if (c->partial_tab) return scan_quote_cm_tab(c, d, e);
    IndentCursor q = *c;
    isize s = q.off;
    while (q.off < e && q.off - s < 4 && d[q.off] == ' ') q.off += 1;
    isize spaces = q.off - s;
    if (q.off < e && d[q.off] == '\t') return scan_quote_cm_tab(c, d, e);
    if (spaces > 3 || q.off >= e || d[q.off] != '>') return 0;
    q.column += spaces + 1;
    q.off += 1;
    if (q.off < e && d[q.off] == ' ') {
        q.off += 1;
        q.column += 1;
    } else if (q.off < e && d[q.off] == '\t') {
        isize width = 4 - (q.column & 3);
        q.column += 1;
        if (width == 1) q.off += 1;
        else q.partial_tab = (u8)(width - 1);
    }
    *c = q;
    return 1;
}

static int scan_quote(String s, int off) {
    int i = off;
    int sp = 0;
    while (sp < 3 && i < s.len && s.data[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (i >= s.len || s.data[i] != '>') return 0;
    i += 1;
    if (i < s.len && s.data[i] == ' ') i += 1;
    return i - off;
}

static MM_WASM_NOINLINE int next_quote(const Container *stk, int at, int end) {
    while (at < end && stk[at].kind != C_QUOTE) at += 1;
    return at;
}

// Markdown.pl starts a list right after a paragraph line only inside another list.
static int in_list(const Container *stk, int depth) {
    for (int k = 0; k < depth; k += 1) if (stk[k].kind == C_LIST) return 1;
    return 0;
}

static MM_PARSER_HOT int match_prefix(const Container *stk, int depth, String raw, isize *off) {
    isize o = 0;
    int m = 0;
    for (; m < depth; m += 1) {
        if (stk[m].kind == C_LIST) continue;
        isize n = (
            stk[m].kind == C_QUOTE
            ? scan_quote(raw, (int)o)
            : item_indent(raw.data, o, raw.len, stk[m].partial_indent)
        );
        if (n == 0) break;
        o += n;
    }
    *off = o;
    return m;
}

static __attribute__((noinline)) int match_prefix_cm(
        const Container *stk, int depth, String raw, IndentCursor *cur) {
    int m = 0;
    for (; m < depth; m += 1) {
        if (stk[m].kind == C_LIST) continue;
        if (stk[m].kind == C_QUOTE) {
            if (!scan_quote_cm(cur, raw.data, raw.len)) break;
        } else {
            IndentCursor item = *cur;
            if (!cm_cursor_columns(&item, raw.data, raw.len, stk[m].indent)) break;
            *cur = item;
        }
    }
    return m;
}

typedef struct {
    isize view, off, len, next;
} CmRefLine;

static isize cm_ref_source_offset(const CmRefLine *lines, isize count, isize at) {
    isize lo = 0, hi = count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (at <= lines[mid].view + lines[mid].len) hi = mid;
        else lo = mid + 1;
    }
    if (lo < count) return lines[lo].off + at - lines[lo].view;
    return count ? lines[count - 1].next : 0;
}

typedef struct {
    u8 *view;
    CmRefLine *lines;
    isize count, len, index;
} CmRefCache;

static CmRefField cm_ref_locate(const CmRefLine *lines, isize count,
                                const u8 *view, String field) {
    if (!field.data) return (CmRefField){0};
    isize s = (isize)(field.data - view);
    return (CmRefField){cm_ref_source_offset(lines, count, s),
                        cm_ref_source_offset(lines, count, s + field.len), 1};
}

static int scan_ref_def_contained(String doc, isize start, isize first_off, const u64 *nl,
                                  const Container *stk, int depth, Arena *scratch,
                                  const ParseRules *dl, CmRefLocated *result, CmRefCache *cache) {
    if (cache->view) goto cached;
    isize first_end = block_line_end(nl, start, doc.len);
    isize next = first_end < doc.len ? first_end + 1 : doc.len;
    int next_may_be_title = 0;
    if (next < doc.len) {
        isize le = block_line_end(nl, next, doc.len);
        String line = {(u8 *)doc.data + next, le - next};
        IndentCursor cur = {0};
        (void)match_prefix_cm(stk, depth, line, &cur);
        isize off = cur.off;
        while (off < line.len && (line.data[off] == ' ' || line.data[off] == '\t')) off += 1;
        next_may_be_title = off < line.len &&
            (line.data[off] == '"' || line.data[off] == '\'' || line.data[off] == '(');
    }
    if (!next_may_be_title) {
        String line = {(u8 *)doc.data + start + first_off, first_end - start - first_off};
        CmRefDef ref;
        if (scan_ref_def_cm(line, 0, &ref, dl)) {
            result->id = (CmRefField){ref.id.data - doc.data, ref.id.data - doc.data + ref.id.len, 1};
            result->url = (CmRefField){ref.url.data - doc.data, ref.url.data - doc.data + ref.url.len, 1};
            result->title = ref.title.data
                ? (CmRefField){ref.title.data - doc.data, ref.title.data - doc.data + ref.title.len, 1}
                : (CmRefField){0};
            result->end = next;
            return 1;
        }
    }
    isize n = doc.len, q = start, count = 0;
    while (q < n) {
        isize le = block_line_end(nl, q, n);
        String line = {(u8 *)doc.data + q, le - q};
        IndentCursor cur = {0};
        int matched = match_prefix_cm(stk, depth, line, &cur);
        isize off = q == start ? first_off : cur.off;
        if (is_blank((String){line.data + off, line.len - off})) break;
        // A block that interrupts lazy continuation ends this container's
        // reference view. Stop before sizing or copying the next list item.
        if (q != start && matched < depth) {
            isize lead = off;
            while (lead < line.len && (line.data[lead] == ' ' || line.data[lead] == '\t')) lead++;
            if (paragraph_interrupts((String){line.data + lead, line.len - lead}, 0, 0,
                                     doc.data, q + lead, le, dl, PARA_LAZY)) break;
        }
        count += 1;
        q = le < n ? le + 1 : n;
    }
    if (!count) return 0;
    u8 *mark = scratch->ptr;
    u8 *view = arena_alloc_nozero(scratch, q - start);
    CmRefLine *lines = arena_alloc_array_nozero(scratch, count, sizeof(CmRefLine));
    if (!view || !lines) {
        // Scratch exhaustion must fail the parse, not turn a definition into prose.
        scratch->ptr = mark;
        scratch->oom = 1;
        return 0;
    }
    isize p = start, v = 0;
    for (isize k = 0; k < count; k += 1) {
        isize le = block_line_end(nl, p, n);
        String line = {(u8 *)doc.data + p, le - p};
        IndentCursor cur = {0};
        (void)match_prefix_cm(stk, depth, line, &cur);
        isize off = p == start ? first_off : cur.off;
        isize len = line.len - off;
        lines[k] = (CmRefLine){v, p + off, len, le < n ? le + 1 : n};
        mem_copy(view + v, line.data + off, len);
        v += len;
        if (le < n) view[v++] = '\n';
        p = le < n ? le + 1 : n;
    }
    *cache = (CmRefCache){view, lines, count, v, 0};

cached:;
    while (cache->index < cache->count && cache->lines[cache->index].next <= start)
        cache->index += 1;
    if (cache->index >= cache->count) return 0;
    CmRefLine line = cache->lines[cache->index];
    isize at = line.view + start + first_off - line.off;
    CmRefDef cached_ref;
    if (at < line.view || at > line.view + line.len ||
        !scan_ref_def_cm((String){cache->view, cache->len}, at, &cached_ref, dl)) return 0;
    result->id = cm_ref_locate(cache->lines, cache->count, cache->view, cached_ref.id);
    result->url = cm_ref_locate(cache->lines, cache->count, cache->view, cached_ref.url);
    result->title = cm_ref_locate(cache->lines, cache->count, cache->view, cached_ref.title);
    isize lo = cache->index, hi = cache->count;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (cached_ref.end <= cache->lines[mid].view + cache->lines[mid].len + 1) hi = mid;
        else lo = mid + 1;
    }
    if (lo == cache->count) return 0;
    result->end = cache->lines[lo].next;
    return 1;
}

static void emit_ref_field_located(Emit *e, MmNodeType type, CmRefField field,
                                   String doc, const u64 *nl,
                                   const Container *stk, int depth) {
    if (!field.present || (field.start == field.end && type != MM_NODE_TITLE)) return;
    if (field.start == field.end ||
        block_line_end(nl, field.start, doc.len) >= field.end) {
        emit_link_field(e, type,
            (String){(u8 *)doc.data + field.start, field.end - field.start},
            type == MM_NODE_TITLE);
        return;
    }
    MmNode *parent = node_create(e, type);
    if (!parent) return;
    isize p = field.start;
    u8 join = MM_JOIN_NONE;
    for (;;) {
        isize le = block_line_end(nl, p, doc.len);
        isize hi = le < field.end ? le : field.end;
        emit_one(e, (String){(u8 *)doc.data + p, hi - p}, MM_NODE_TEXT, join);
        if (le >= field.end) break;
        p = le + 1;
        String line = {(u8 *)doc.data + p, block_line_end(nl, p, doc.len) - p};
        IndentCursor cur = {0};
        (void)match_prefix_cm(stk, depth, line, &cur); // a lazy line keeps what it matched stripped
        p += cur.off;
        join = MM_JOIN_NL;
        if (p > field.end) break;
    }
    node_close(e, parent);
}

static inline CmRefField cm_ref_source_field(String doc, String field) {
    if (!field.data) return (CmRefField){0};
    isize start = (isize)(field.data - doc.data);
    return (CmRefField){start, start + field.len, 1};
}

static __attribute__((noinline)) int scan_ref_def_located(String doc, isize start, isize first_off,
                                     const u64 *nl, const Container *stk, int depth,
                                     Arena *scratch, const ParseRules *dl, CmRefLocated *out,
                                     CmRefCache *cache) {
    if (depth && cache) return scan_ref_def_contained(doc, start, first_off, nl, stk, depth, scratch, dl, out, cache);
    if (depth) {
        u8 *mark = scratch->ptr;
        CmRefCache local = {0};
        int ok = scan_ref_def_contained(doc, start, first_off, nl, stk, depth, scratch, dl, out, &local);
        scratch->ptr = mark;
        return ok;
    }
    CmRefDef ref;
    if (!scan_ref_def_cm(doc, start, &ref, dl)) return 0;
    *out = (CmRefLocated){cm_ref_source_field(doc, ref.id),
                         cm_ref_source_field(doc, ref.url),
                         cm_ref_source_field(doc, ref.title), ref.end};
    return 1;
}

static void emit_ref_def_located(Emit *e, MmNode *refs, CmRefLocated ref, String doc,
                                 const u64 *nl, const Container *stk, int depth) {
    MmNode *def = node_create(e, MM_NODE_REF_DEF);
    if (!def) return;
    e->ref_def_count++;
    emit_ref_field_located(e, MM_NODE_URL, ref.url, doc, nl, stk, depth);
    emit_ref_field_located(e, MM_NODE_TITLE, ref.title, doc, nl, stk, depth);
    emit_ref_field_located(e, MM_NODE_LABEL, ref.id, doc, nl, stk, depth);
    def->text_off = (u32)(ref.id.start - 1);
    def->block_end = before_line_ending(e->doc, (u32)ref.end);
    node_close(e, def);
    refs->block_end = def->block_end;
}

static String md_ref_line(String doc, const u64 *nl, isize pos, const Container *stk, int depth) {
    if (pos >= doc.len) return (String){0};
    String line = {doc.data + pos, block_line_end(nl, pos, doc.len) - pos};
    isize off = 0;
    if (depth && match_prefix(stk, depth, line, &off) < depth) return (String){0};
    return (String){line.data + off, line.len - off};
}

static u32 list_source_end(const u8 *source, u32 next, u32 raw_end) {
    while (next > raw_end) {
        u32 end = before_line_ending(source, next), at = end;
        while (at > raw_end && source[at - 1] != '\n' && char_is_space(source[at - 1])) at -= 1;
        if (at > raw_end && source[at - 1] != '\n') return end;
        next = at;
    }
    return raw_end;
}

static void cont_pop_to(Emit *e, Container *stk, int *depth, int target, u32 next, u32 raw_end) {
    Arena *a = e->a;
    u32 item_end = 0;
    while (*depth > target) {
        Container *c = &stk[--*depth];
        node_close(e, c->node);
        if (c->kind == C_QUOTE) {
            c->node->block_end = before_line_ending(e->doc, next);
        } else if (c->kind == C_ITEM) {
            if (!item_end) item_end = list_source_end(e->doc, next, raw_end);
            c->node->block_end = item_end;
        } else {
            c->node->block_end = stk[*depth + 1].node->block_end;
            MmNode *base = (MmNode *)a->base;
            isize li = node_index(a, c->node);
            i16 loose = (i16)(c->node->aux & MM_AUX_LOOSE);
            for (isize it = li + 1; it < c->node->skip; it = base[it].skip) {
                base[it].aux = (i16)((base[it].aux & ~MM_AUX_LOOSE) | loose);
            }
        }
    }
}

static void raw_container_break(Container *stk, int depth, int *popped, u32 start) {
    for (int k = depth; k < *popped; ++k)
        if (stk[k].kind == C_LIST || stk[k].kind == C_ITEM) stk[k].node->block_end = start;
    *popped = 0;
}

// The next nonblank line determines which list owns a pending blank.
static void list_resolve_blank(Emit *e, Container *stk, int depth, int matched, int sibling) {
    int owner = -1;
    for (int k = depth - 1; k >= 0; k -= 1) {
        if (stk[k].kind != C_LIST || !stk[k].blank_pending) continue;
        if (owner < 0 && (matched > k + 1 || (matched == k + 1 && sibling))) owner = k;
    }
    for (int k = 0; k < depth; k += 1)
        if (stk[k].kind == C_LIST) stk[k].blank_pending = 0;
    int visible = 0;
    if (owner >= 0) {
        const MmNode *nodes = (const MmNode *)e->a->base;
        for (isize i = node_index(e->a, stk[owner + 1].node) + 1;
             i < node_total(e); i = nodes[i].skip) {
            if (nodes[i].type != MM_NODE_REF_DEFS) { visible = 1; break; }
        }
    }
    if (owner >= 0 && (sibling || visible))
        stk[owner].node->aux |= MM_AUX_LOOSE;
}

// A byte is special when its two nibble lookups share a set bit.
// '$' (0x24) adds bit 0 to entry 4 of the low table.
static const u8 g_lo_lut[2][16] = {
    {0x08, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0x14, 0x06, 0x14, 0, 0x04},
    {0x08, 0x01, 0, 0, 1, 0, 0, 0, 0, 0, 0x01, 0x14, 0x06, 0x14, 0, 0x04},
};
static const u8 g_hi_lut[16] = {
    0x00, 0x00, 0x01, 0x02, 0x00, 0x04, 0x08, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static inline b32 is_special(int math, u8 c) {
    return (g_lo_lut[math][c & 15] & g_hi_lut[c >> 4]) != 0;
}

#if defined(__aarch64__) || defined(__wasm_simd128__)
static const u8 g_eol_lut[16] = {['\n'] = 255, ['\r'] = 255};
#endif

static b32 is_hr(const u8 *d, isize cs, isize le) {
    u8 f = d[cs];
    if (f != '-' && f != '*' && f != '_') return 0;
    isize cnt = 0;
    for (isize i = cs; i < le; i += 1) {
        if (d[i] == f) {
            cnt += 1;
        } else if (d[i] != ' ' && d[i] != '\t') {
            return 0;
        }
    }
    return cnt >= 3;
}

typedef struct { u64 *nl; u64 *stop; u64 *sp; u64 *wsnl; b32 has_cr; isize breaks; } NlStop;

#define WS_SET ((1ULL << '\t') | (1ULL << '\n') | (1ULL << '\v') | (1ULL << '\f') \
                | (1ULL << '\r') | (1ULL << ' '))
static inline b32 is_line_ws(u8 c) { return c < 64 && ((WS_SET >> c) & 1); }

// stop marks newlines not followed by an ASCII letter. wsnl marks preceding whitespace,
// which may need stripping even when it does not form a hard break.
static inline u64 stop_bits(const u8 *d, isize j, isize n, u64 nlw, u64 *wsw, b32 *cr, isize *breaks) {
    u64 sw = 0, ww = 0, m = nlw;
    while (m) {
        isize b = __builtin_ctzll(m);
        m &= m - 1;
        isize i = j + b;
        *breaks += 1;
        *cr |= d[i] == '\r';
        u8 c = (i + 1 < n) ? (u8)(d[i + 1] | 0x20) : 0;
        // Accumulate both flags without branching on the surrounding text.
        sw |= (u64)!(c >= 'a' && c <= 'z') << b;
        ww |= (u64)(i >= 1 && is_line_ws(d[i - 1])) << b;
    }
    *wsw = ww;
    return sw;
}

#if defined(__aarch64__)
static inline __attribute__((always_inline)) void scan_word(const u8 *block, int math, u64 *nl, u64 *sp) {
    uint8x16_t eol = vld1q_u8(g_eol_lut);
    uint8x16_t lo_lut = vld1q_u8(g_lo_lut[math]), hi_lut = vld1q_u8(g_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F);
    uint8x16_t a0 = vld1q_u8(block), a1 = vld1q_u8(block + 16);
    uint8x16_t a2 = vld1q_u8(block + 32), a3 = vld1q_u8(block + 48);
    *nl = bits64(
        vqtbl1q_u8(eol, a0), vqtbl1q_u8(eol, a1),
        vqtbl1q_u8(eol, a2), vqtbl1q_u8(eol, a3));
    uint8x16_t l0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib)), h0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
    uint8x16_t l1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib)), h1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
    uint8x16_t l2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib)), h2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
    uint8x16_t l3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib)), h3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));
    *sp = bits64(vtstq_u8(l0, h0), vtstq_u8(l1, h1),
                 vtstq_u8(l2, h2), vtstq_u8(l3, h3));
}
#elif defined(__wasm_simd128__)
static inline __attribute__((always_inline)) void scan_word(const u8 *block, int math, u64 *nl, u64 *sp) {
    v128_t eol = wasm_v128_load(g_eol_lut);
    v128_t lo_lut = wasm_v128_load(g_lo_lut[math]), hi_lut = wasm_v128_load(g_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    v128_t a0 = wasm_v128_load(block), a1 = wasm_v128_load(block + 16);
    v128_t a2 = wasm_v128_load(block + 32), a3 = wasm_v128_load(block + 48);
    *nl = wasm_bits64(
        wasm_i8x16_swizzle(eol, a0), wasm_i8x16_swizzle(eol, a1),
        wasm_i8x16_swizzle(eol, a2), wasm_i8x16_swizzle(eol, a3));
    v128_t l0 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a0, nib)), h0 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a0, 4));
    v128_t l1 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a1, nib)), h1 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a1, 4));
    v128_t l2 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a2, nib)), h2 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a2, 4));
    v128_t l3 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a3, nib)), h3 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a3, 4));
    *sp = wasm_bits64(
        wasm_i8x16_ne(wasm_v128_and(l0, h0), zero), wasm_i8x16_ne(wasm_v128_and(l1, h1), zero),
        wasm_i8x16_ne(wasm_v128_and(l2, h2), zero), wasm_i8x16_ne(wasm_v128_and(l3, h3), zero));
}
#endif

#if defined(__aarch64__) || defined(__wasm_simd128__)
// End the load at EOF and discard the prefix belonging to the previous word.
static inline __attribute__((always_inline)) void scan_tail(NlStop *r, const u8 *d, isize n, isize tail, int math) {
    u64 nlw, spw;
    int overlap = (int)(64 - (n - tail));
    scan_word(d + n - 64, math, &nlw, &spw);
    nlw >>= overlap;
    r->nl[tail >> 6] = nlw;
    r->sp[tail >> 6] = spw >> overlap;
    r->stop[tail >> 6] = stop_bits(d, tail, n, nlw, &r->wsnl[tail >> 6], &r->has_cr, &r->breaks);
}
#endif

// A CR invalidates all bitmaps. The caller normalizes and rescans.
static NlStop scan_nl_stop(String input, Arena *a, int math) {
    NlStop r = {0};
    isize n = input.len;
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    r.nl = arena_alloc_tail_array_nozero(a, words, 4 * sizeof(u64));
    if (!r.nl) return r;
    r.stop = r.nl + words;
    r.sp = r.stop + words;
    r.wsnl = r.sp + words;
    const u8 *d = input.data;
#if defined(__aarch64__) || defined(__wasm_simd128__)
    r.nl[words - 1] = 0;
    r.stop[words - 1] = 0;
    r.sp[words - 1] = 0;
    r.wsnl[words - 1] = 0;
#else
    for (isize w = 0; w < words; w += 1) {
        r.nl[w] = 0;
        r.stop[w] = 0;
        r.sp[w] = 0;
        r.wsnl[w] = 0;
    }
#endif
    isize j = 0;
    // Tail order is intentional: WASM scans it first, ARM after the full words.
#if defined(__wasm_simd128__)
    isize tail = n & ~(isize)63;
    if (tail && tail < n) {
        scan_tail(&r, d, n, tail, math);
        if (r.has_cr) return (NlStop){.has_cr = 1};
    }
#endif
#if defined(__aarch64__) || defined(__wasm_simd128__)
    for (; j + 64 <= n; j += 64) {
        u64 nlw, spw;
        scan_word(d + j, math, &nlw, &spw);
        r.nl[j >> 6] = nlw;
        r.sp[j >> 6] = spw;
        r.stop[j >> 6] = stop_bits(d, j, n, nlw, &r.wsnl[j >> 6], &r.has_cr, &r.breaks);
        if (r.has_cr) return (NlStop){.has_cr = 1};
    }
#endif
#if defined(__wasm_simd128__)
    if (tail) return r;
#elif defined(__aarch64__)
    if (j && j < n) {
        scan_tail(&r, d, n, j, math);
        if (r.has_cr) return (NlStop){.has_cr = 1};
    }
    if (j) return r;
#endif
    for (; j < n; j += 1) {
        u8 ch = d[j];
        if (is_special(math, ch)) r.sp[j >> 6] |= 1ULL << (j & 63);
        if (ch != '\n' && ch != '\r') continue;
        if (ch == '\r') return (NlStop){.has_cr = 1};
        r.breaks += 1;
        r.nl[j >> 6] |= 1ULL << (j & 63);
        u8 c = (j + 1 < n) ? (u8)(d[j + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) r.stop[j >> 6] |= 1ULL << (j & 63);
        if (j >= 1 && is_line_ws(d[j - 1])) r.wsnl[j >> 6] |= 1ULL << (j & 63);
    }
    return r;
}

static void leaf_sp(const u8 *d, isize nn, u64 *sp, int math) {
    isize j = 0;
#if defined(__aarch64__) || defined(__wasm_simd128__)
    for (; j + 64 <= nn; j += 64) {
        u64 unused;
        scan_word(d + j, math, &unused, &sp[j >> 6]);
    }
#endif
    for (; j < nn; j += 1) {
        if (!(j & 63)) sp[j >> 6] = 0;
        sp[j >> 6] |= (u64)is_special(math, d[j]) << (j & 63);
    }
}

#if defined(__aarch64__)
typedef struct {
    const u64 *bitmap;
    isize word, end, limit; // current/exclusive-end word indexes, byte limit
    u64 pending;
} InlineBitmapCursor;

static inline __attribute__((always_inline)) InlineBitmapCursor inline_bits_init(const u64 *bitmap, isize lo, isize hi) {
    InlineBitmapCursor c = {0};
    c.bitmap = bitmap;
    c.word = lo >> 6;
    c.end = (hi + 63) >> 6;
    c.limit = hi;
    if (lo < hi) c.pending = bitmap[c.word] & (~0ULL << (lo & 63));
    else c.word = c.end;
    return c;
}

static inline __attribute__((always_inline)) isize inline_bits_next(InlineBitmapCursor *c) {
    while (!c->pending) {
        if (++c->word >= c->end) return c->limit;
        c->pending = c->bitmap[c->word];
    }
    isize pos = (c->word << 6) + __builtin_ctzll(c->pending);
    c->pending &= c->pending - 1;
    return pos;
}

static inline __attribute__((always_inline)) void inline_bits_skip(InlineBitmapCursor *c, isize pos) {
    if (pos >= c->limit) { c->word = c->end; c->pending = 0; return; }
    isize word = pos >> 6;
    if (word != c->word) {
        c->word = word;
        c->pending = c->bitmap[word];
    }
    c->pending &= ~0ULL << (pos & 63);
}
#endif

// End of the wikilink whose `[[` is at `p`, or 0. `*close` caches the first `]]`,
// or the line end if none, so repeated openers do not search a line again.
static __attribute__((noinline)) isize wiki_end(const u8 *d, isize p, isize hi, isize *close, int cell) {
    isize s = p + 2, c = *close;
    if (c < s) {
        c = find_any4(d, s, hi, ']', '\n', ']', '\n');
        while (c < hi && d[c] != '\n' && !(c + 1 < hi && d[c + 1] == ']'))
            c = find_any4(d, c + 1, hi, ']', '\n', ']', '\n');
        *close = c;
    }
    if (c >= hi || d[c] != ']') return 0;
    while (s < c && (d[s] == ' ' || d[s] == '\t')) s += 1;
    if (cell && d[s] == '\\' && d[s + 1] == '|') return 0;
    return s < c && d[s] != '|' ? c + 2 : 0;
}

// TeX has many backslashes. Only count the ones directly before a candidate.
static isize math_dollar(const u8 *d, isize from, isize hi, int display) {
    for (isize c = from; (c = find_any4(d, c, hi, '$', '$', '$', '$')) < hi; c += 1) {
        if (display && (c + 1 == hi || d[c + 1] != '$')) continue;
        isize start = c;
        while (start > from && d[start - 1] == '\\') start -= 1;
        if (!((c - start) & 1)) return c;
    }
    return hi;
}

// End of the math opening at `p`, 0 if there is none, or -1 if a later line may
// close it. `*close` caches the next `$$`, as in wiki_end.
static __attribute__((noinline)) isize math_end(const u8 *d, isize p, isize hi, isize *close, int more) {
    int display = p + 1 < hi && d[p + 1] == '$';
    isize s = p + 1 + display, c = display ? *close : -1;
    if (!display && s < hi && (d[s] == ' ' || d[s] == '\t')) return 0;
    if (c < s) {
        c = math_dollar(d, s, hi, display);
        if (display) *close = c;
    }
    if (c >= hi) return more ? -1 : 0;
    if (!display && (d[c - 1] == ' ' || d[c - 1] == '\t' || (c + 1 < hi && char_is_digit(d[c + 1])))) return 0;
    while (s < c && char_is_space(d[s])) s += 1;
    return s < c ? c + 1 + display : 0;
}

static isize scan_inline_into(String input, isize off, isize len, const u64 *sp,
                              Token *t, isize count, u32 mask, const ParseRules *dl,
                              int seg_has_next, int seg_bounded, isize capacity) {
    const u8 *d = input.data;
    isize n = input.len;
    isize hi = off + len;
    isize inert_until = off;
    int open_seen = 0;
    isize escaped_tick = -1;
    isize line_end = -1;
    AngleMisses misses = {0};
    isize wiki_close = -1, math_close = -1;
    isize cover_end = off; // of every wikilink and math so far, live or not
#define NLR_PUSH(TK) do { if (count >= capacity) return -1; t[count++] = (TK); } while (0)
#if defined(__aarch64__)
    InlineBitmapCursor cursor = inline_bits_init(sp, off, hi);
    for (isize p = inline_bits_next(&cursor); p < hi; p = inline_bits_next(&cursor)) {
#else
    for (isize p = bits_next(sp, off, hi); p < hi; p = bits_next(sp, p + 1, hi)) {
#endif
        if (p < inert_until) continue;
        u8 ch = d[p];
        switch (ch) {
        case '\\':
            for (;;) {
                if (!(p + 1 < hi && dl->escapee[d[p + 1]])) {
                    if (dl->break_backslash) {
                        isize e = p + 1;
                        if ((e < hi && d[e] == '\n') || (e == hi && seg_has_next))
                            NLR_PUSH(((Token){(u32)p, (u32)(e - p), (u8)TOK_BREAK, 0, {0}, 0}));
                    }
                    break;
                }
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_ESCAPE, 0, {0}, 0}));
                if (dl->escape_amp_raw && d[p + 1] == '&')
                    NLR_PUSH(((Token){(u32)(p + 1), 1, (u8)TOK_RAW_AMP, 0, {0}, 0}));
                if (d[p + 1] == '`') { escaped_tick = p + 1; break; }
#if defined(__wasm__)
                if (p + 2 < hi && d[p + 2] == '\\') { p += 2; continue; }
#endif
                inert_until = p + 2;
                break;
            }
            break;
        case '`': {
            if (!(mask & IM_CODE)) break;
            isize j = p + 1;
            while (j < hi && d[j] == '`') j += 1;
            u8 fl = (p == escaped_tick) ? (u8)TOKF_ESCAPED : 0;
            NLR_PUSH(((Token){(u32)p, (u32)(j - p), (u8)TOK_CODE, fl, {0}, 0}));
#if defined(__aarch64__)
            if (j > p + 1) inline_bits_skip(&cursor, j);
#else
            p = j - 1;
#endif
            break;
        }
        case '*': case '_': {
            if (!(mask & IM_EMPH)) break;
            isize j = p + 1;
            while (j < hi && d[j] == ch) j += 1;
            u8 prev = p > 0 && !(seg_bounded && p == off) ? d[p - 1] : 0;
            u8 next = j < n && !(seg_bounded && j == hi) ? d[j] : 0;
            b32 can_open, can_close, word_open, word_close;
            if (!dl->flanking_cm) {
                can_open = next != 0 && !char_is_space(next);
                can_close = prev != 0 && !char_is_space(prev);
                word_open = can_open && is_word_char(prev);
                word_close = can_close && is_word_char(next);
            } else {
                u32 before = prev < 0x80 ? prev : cm_flank_before(input, p);
                u32 after = next < 0x80 ? next : cm_flank_after(input, j);
#if defined(__aarch64__) && !defined(__wasm__)
                b32 nsp = after < 128 ? (emphasis_ascii_class((u8)after) & 2) != 0 : cm_flank_space(after);
                b32 psp = before < 128 ? (emphasis_ascii_class((u8)before) & 2) != 0 : cm_flank_space(before);
                b32 npu = !nsp && (after < 128 ? (emphasis_ascii_class((u8)after) & 4) != 0 : cm_flank_punct(after));
                b32 ppu = !psp && (before < 128 ? (emphasis_ascii_class((u8)before) & 4) != 0 : cm_flank_punct(before));
#else
                b32 nsp = after == 0 || cm_flank_space(after);
                b32 psp = before == 0 || cm_flank_space(before);
                b32 npu = !nsp && cm_flank_punct(after);
                b32 ppu = !psp && cm_flank_punct(before);
#endif
                b32 left = !nsp && (!npu || psp || ppu);
                b32 right = !psp && (!ppu || nsp || npu);
                if (ch == '_') {
                    can_open = left && (!right || ppu);
                    can_close = right && (!left || npu);
                } else {
                    can_open = left;
                    can_close = right;
                }
                word_open = word_close = 0;
            }
            if (can_open || can_close) {
                u8 fl = (u8)((can_open ? TOKF_CAN_OPEN : 0) | (can_close ? TOKF_CAN_CLOSE : 0)
                           | (word_open ? TOKF_WORD_OPEN : 0) | (word_close ? TOKF_WORD_CLOSE : 0));
                u8 kind = ((j - p) % 2 == 0) ? (u8)TOK_STRONG : (u8)TOK_EMPH;
                NLR_PUSH(((Token){(u32)p, (u32)(j - p), kind, fl, {0}, 0}));
            }
#if defined(__aarch64__)
            if (j > p + 1) inline_bits_skip(&cursor, j);
#else
            p = j - 1;
#endif
            break;
        }
        case '!':
            if ((mask & IM_LINK) && p + 1 < hi && d[p + 1] == '[') {
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_BANG, 0, {0}, 0}));
            }
            break;
        case '<': {
            if (!(mask & IM_ANGLE)) break;
            if (p >= line_end) {
                line_end = find_any4(d, p + 1, hi, '\n', '\n', '\n', '\n');
            }
            isize le = line_end;
            u8 akind = 0;
            isize alen = scan_angle(d, p, le, &akind, dl->angle_cm, &misses);
            if (alen > 0) {
                NLR_PUSH(((Token){(u32)p, (u32)alen, akind, 0, {0}, 0}));
                // A backtick inside a tag can close a code span opened before the tag.
                // One that starts inside a wikilink or math may end after it.
                if (p >= cover_end && !((mask & IM_CODE) &&
                      find_any4(d, p + 1, p + alen, '`', '`', '`', '`') < p + alen)) {
#if defined(__aarch64__)
                    inline_bits_skip(&cursor, p + alen);
#else
                    p += alen - 1;
#endif
                }
            } else if (dl->angle_cm
                           ? alen < 0
                           : (p + 1 < hi && d[p + 1] != ' ' && d[p + 1] != '\t' &&
                              d[p + 1] != '\n')) {
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_ANGLE_OPEN, 0, {0}, 0}));
            }
            break;
        }
        case '[':
            if ((mask & IM_WIKI) && p + 1 < hi && d[p + 1] == '[') {
                isize end = wiki_end(d, p, hi, &wiki_close, dl->table_cell);
                if (end) {
                    // A preceding TOK_BANG belongs to this embed. Escaped bangs stay text.
                    isize start = p;
                    if (count && t[count - 1].kind == TOK_BANG) start = t[--count].off;
                    NLR_PUSH(((Token){(u32)start, (u32)(end - start), (u8)TOK_WIKI, 0, {0}, 0}));
                    open_seen = 1;
                    inert_until = p + 2;
                    if (end > cover_end) cover_end = end;
                    break;
                }
            }
            __attribute__((fallthrough));
        case ']': case '{': case '}': {
            int is_curly = ch == '{' || ch == '}';
            if (!(mask & (is_curly ? IM_CURLY : IM_LINK))) break;
            static const u8 one[128] = {
                ['['] = TOK_LINK_OPEN,  [']'] = TOK_LINK_CLOSE,
                ['{'] = TOK_CURLY_OPEN, ['}'] = TOK_CURLY_CLOSE,
            };
            if (ch == '[') open_seen = 1;
            else if (ch == ']' && !open_seen) break;
            NLR_PUSH(((Token){(u32)p, 1, one[ch], 0, {0}, 0}));
            break;
        }
        case '$': {
            // Only resolution knows which earlier openers survived code, tags and links.
            isize end = math_end(d, p, hi, &math_close, seg_has_next);
            if (!end) break;
            int adjacent = p > off && d[p - 1] == '$' && p != inert_until;
            u8 kind = end < 0 ? TOK_MATH_OPEN : adjacent ? TOK_MATH_CONT : TOK_MATH;
            NLR_PUSH(((Token){(u32)p, (u32)(end < 0 ? 1 : end - p), kind, 0, {0}, 0}));
            if (end > cover_end) cover_end = end;
            break;
        }
        default:
            break;
        }
    }
#undef NLR_PUSH
    return count;
}

static inline int range_has_hard_break(const u8 *d, const u64 *wsnl, isize lo, isize hi) {
    for (isize i = bits_next(wsnl, lo, hi); i < hi; i = bits_next(wsnl, i + 1, hi)) {
        if (i >= lo + 2 && d[i - 1] == ' ' && d[i - 2] == ' ') return 1;
    }
    return 0;
}

static inline int leaf_is_plain(const u8 *d, const u64 *sp, isize lo, isize hi) {
    for (isize q = bits_next(sp, lo, hi); q < hi; q = bits_next(sp, q + 1, hi)) {
        u8 c = d[q];
        if (c != ']' && c != '!') return 0;
    }
    return 1;
}

static int code_leaf_tokens(String input, const Seg *seg, Token *tokens) {
    isize lo = seg->off, hi = lo + seg->len;
    const u8 *d = input.data;
    if (hi - lo < 3 || d[lo] != '`' || d[lo + 1] == '`' || d[hi - 1] != '`') return 0;
    if (find_any4(d, lo + 1, hi, '`', '`', '`', '`') != hi - 1) return 0;
    tokens[0] = (Token){.off = (u32)lo, .len = 1, .kind = (u8)TOK_CODE};
    tokens[1] = (Token){.off = (u32)(hi - 1), .len = 1, .kind = (u8)TOK_CODE};
    return 1;
}

static void block_extent(MmNode *node, isize start, isize end) {
    if (!node) return;
    node->text_off = (u32)start;
    node->block_end = (u32)end;
}

static void resolve_segs(Emit *e, MmNode *node, String input, const Seg *segs, isize s0, isize nseg,
                             int allow_break, Arena *a, Arena *scratch,
                             const u64 *doc_sp, const u64 *nl, const u64 *wsnl,
                             const ParseRules *dl) {
    if (nseg <= 0) return;
    isize lo = segs[s0].off, hi = segs[s0 + nseg - 1].off + segs[s0 + nseg - 1].len;
    if (node->type == MM_NODE_PARAGRAPH) block_extent(node, lo, hi);
    int starts_with_tick = 0;
#if defined(__wasm__)
    // A code opener rules out plain text without loading the bitmap.
    starts_with_tick = lo < hi && input.data[lo] == '`';
#endif
    // Gaps between segments contain only quote prefixes and whitespace, never inline markers.
    if (!starts_with_tick && leaf_is_plain(input.data, doc_sp, lo, hi)) {
        BSTAT(inline_plain, 1);
        BSTAT(inline_plain_bytes, hi - lo);
        BSTAT(inline_single, nseg == 1);
        BSTAT(inline_zero_copy, nseg > 1);
        while (lo < hi && (input.data[lo] == ' ' || input.data[lo] == '\t')) lo += 1;
        while (hi > lo && (input.data[hi - 1] == ' ' || input.data[hi - 1] == '\t')) hi -= 1;
        if (lo >= hi) return;
        isize first_nl = bits_next(nl, lo, hi);
        int multiline = first_nl < hi;
        if (!multiline) {
            BSTAT(text_runs, 1);
            BSTAT(text_single, 1);
            emit_slice_node(e, (u32)lo, (u32)(hi - lo), MM_NODE_TEXT, MM_JOIN_NONE, MM_TEXT_NO_WS_NL);
            return;
        }
        int ws_at_nl = bits_next(wsnl, first_nl, hi) < hi;
        Parser pp = {0};
        pp.dl = dl;
        pp.e = e;
        pp.gd = input.data;
        pp.doc = input.data;
        pp.arena = a;
        pp.nl = nl;
        pp.multiline = multiline;
#ifdef BENCH_STATS
        pp.first_nl = first_nl;
#endif
        pp.ws_at_nl = ws_at_nl;
        pp.allow_break = allow_break && ws_at_nl &&
                         range_has_hard_break(input.data, wsnl, lo, hi);
        isize ro = lo;
        for (isize s = 1; s < nseg; s += 1) {
            const Seg *pr = &segs[s0 + s - 1], *sg = &segs[s0 + s];
            isize re = (isize)pr->off + pr->len + 1; // through the seam's '\n'
            if ((isize)sg->off > re) {
                emit_text_run(&pp, input.data, ro, re);
                ro = sg->off;
            }
        }
        emit_text_run(&pp, input.data, ro, hi);
        return;
    }
    isize sum = segs[s0].len;
    for (isize s = 1; s < nseg; s += 1) sum += segs[s0 + s].len;
    Arena *sa = scratch;
    u8 *scratch_mark = sa->ptr;
    Token code_tokens[2];
    int code_leaf = nseg == 1 && (dl->inline_mask & IM_CODE) &&
                    code_leaf_tokens(input, &segs[s0], code_tokens);
    if (code_leaf && !dl->table_cell && nl && bits_next(nl, lo, hi) == hi &&
        !(input.data[lo + 1] == ' ' && input.data[hi - 2] == ' ')) {
        BSTAT(inline_single, 1);
        BSTAT(inline_tokens, 2);
        BSTAT(code_spans, 1);
        MmNode *span = node_create(e, MM_NODE_CODE_SPAN);
        if (span) {
            emit_slice_node(e, (u32)(lo + 1), (u32)(hi - lo - 2), MM_NODE_TEXT,
                            MM_JOIN_NONE, wsnl ? MM_TEXT_NO_WS_NL : 0);
            node_close(e, span);
        }
        return;
    }
    Token *t = code_tokens;
    if (!code_leaf) {
        isize capacity = sum + nseg + 1;
        if (nseg == 1 && sum >= 4096) {
            // No seams or joined-store rescan. Each special byte starts at most
            // two tokens (CommonMark's escaped '&' emits a second one).
            isize specials = bits_count(doc_sp, lo, hi);
            if (specials < capacity / 2) capacity = 2 * specials;
        }
        t = arena_alloc_array_nozero(sa, capacity, (isize)sizeof(Token));
        if (!t) return;
    }

    isize count = code_leaf ? 2 : 0;
    for (isize s = 0; !code_leaf && s < nseg; s += 1) {
        const Seg *sg = &segs[s0 + s];
        if (s) {
            const Seg *pr = &segs[s0 + s - 1];
            isize nlpos = pr->off + pr->len;
            t[count++] = (Token){(u32)nlpos, (u32)(sg->off - nlpos), (u8)TOK_SEAM, (u8)TOKF_SEAM, {0}, 0};
        }
        count = scan_inline(input, sg->off, sg->len, doc_sp, t, count, dl->inline_mask, dl,
                            s + 1 < nseg, 1);
    }
    InlineTokens g = {input.data, lo, hi, t, count, input.len, doc_sp};

    BSTAT(inline_single, nseg == 1);
    BSTAT(inline_tokens, count);

    int copied = 0;
    if (nseg > 1 && !inline_zero_copy_ok(input.data, input.len, t, count, dl)) {
        isize total = sum + nseg - 1;
        u8 *buf = arena_alloc_nozero(sa, total);
        if (!buf) goto inline_done;
        u64 *lsp = arena_alloc_array_nozero(sa, (total + 63) >> 6, sizeof(u64));
        if (!lsp) goto inline_done;
        isize bn = 0;
        for (isize s = 0; s < nseg; s += 1) {
            if (s) buf[bn++] = '\n';
            const Seg *sg = &segs[s0 + s];
            __builtin_memcpy(buf + bn, input.data + sg->off, sg->len);
            bn += sg->len;
        }
        leaf_sp(buf, bn, lsp, (dl->inline_mask & IM_MATH) != 0);
        String cb = {buf, bn};
        isize c2 = scan_inline(cb, 0, bn, lsp, t, 0, dl->inline_mask, dl, 0, 0);
        g = (InlineTokens){buf, 0, bn, t, c2, bn, lsp};
        copied = 1;
        BSTAT(inline_copied, 1);
        BSTAT(inline_copied_bytes, bn);
    }
    BSTAT(inline_zero_copy, nseg > 1 && !copied);

    isize first_nl = bits_next(nl, lo, hi);
    int multiline = first_nl < hi;
    int ws_at_nl = multiline && bits_next(wsnl, first_nl, hi) < hi;
    int hard_break = allow_break && ws_at_nl && range_has_hard_break(input.data, wsnl, lo, hi);

    inline_trim(&g);
    Parser pp = {0};
    pp.e = e;
    pp.arena = a;
    pp.scratch = sa;
    pp.allow_break = hard_break;
    pp.dl = dl;
    pp.doc = input.data;
    pp.gd = g.D;
    pp.segs = copied ? segs + s0 : NULL;
    pp.nseg = copied ? nseg : 0;
    pp.nl = nl;
#ifdef BENCH_STATS
    pp.first_nl = first_nl;
#endif
    pp.multiline = multiline;
    pp.ws_at_nl = ws_at_nl;
    pp.tk_end = g.t + g.n;
    isize brace_fuel = 64 * g.n + 1024;
    pp.brace_fuel = &brace_fuel;
    u8 *tail = sa->end;
    TitleSeeks titles = {.scratch = sa, .leaf = {(u8 *)g.D + g.start, g.end - g.start}};
    pp.titles = &titles;
    resolve_tokens(&pp, node, g, dl->inline_mask);
    sa->end = tail;
inline_done:
    sa->ptr = scratch_mark; // preserve sticky OOM while releasing transient bytes
}

static MM_WASM_NOINLINE void table_cell_inline(Emit *e, MmNode *cell, String input, String content,
                              Arena *a, Arena *scratch, const u64 *doc_sp,
                              const u64 *nl, const u64 *wsnl, const ParseRules *dl) {
    isize off = content.data - input.data;
    if (leaf_is_plain(input.data, doc_sp, off, off + content.len)) {
        emit_one(e, content, MM_NODE_TEXT, MM_JOIN_NONE);
        return;
    }

    Seg seg = {(u32)off, (u32)content.len};
    resolve_segs(e, cell, input, &seg, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
}

static MM_PARSER_HOT int atx(String rest, int *level, isize *hs, isize *he, const ParseRules *dl) {
    isize i = 0;
    while (i < rest.len && i < 3 && rest.data[i] == ' ') i += 1;
    isize h = i;
    while (h < rest.len && rest.data[h] == '#') h += 1;
    isize run = h - i;
    if (run < 1 || run > 6) return 0;
    if (h < rest.len && rest.data[h] != ' ' && rest.data[h] != '\t') return 0;
    if (!level) return 1;
    isize cs = h;
    while (cs < rest.len && (rest.data[cs] == ' ' || rest.data[cs] == '\t')) cs += 1;
    isize ce = rest.len;
    while (ce > cs && (rest.data[ce - 1] == ' ' || rest.data[ce - 1] == '\t')) ce -= 1;
    isize r = ce;
    while (r > cs && rest.data[r - 1] == '#') r -= 1;
    if (r < ce && (!dl->atx_close_cm || r == cs ||
                   rest.data[r - 1] == ' ' || rest.data[r - 1] == '\t')) {
        ce = r;
        while (ce > cs && (rest.data[ce - 1] == ' ' || rest.data[ce - 1] == '\t')) ce -= 1;
    }
    *level = (int)run;
    *hs = cs;
    *he = ce;
    return 1;
}

typedef struct {
    isize len;    // core marker plus first whitespace byte, if present
    u8 ordered;
    u8 delim;
    u8 digits;
    u8 is_one;
    u8 empty;
} ListMarker;

static MM_PARSER_HOT ListMarker list_marker(String content, const ParseRules *dl) {
    ListMarker m = {0};
    if (!content.len) return m;
    u8 f = content.data[0];
    if (f != '-' && f != '*' && f != '+' && !char_is_digit(f)) return m;
    if (f == '-' || f == '*' || f == '+') {
        if (content.len == 1) {
            if (!dl->list_cm) return m;
            m.len = 1;
            m.empty = 1;
        } else {
            if (content.data[1] != ' ' && content.data[1] != '\t') return m;
            m.len = 2;
        }
        m.delim = f;
    } else {
        isize i = 0;
        while (i < content.len && char_is_digit(content.data[i])) i += 1;
        if (dl->list_cm && i > 9) return m;
        if (i >= content.len || (!dl->list_cm && i + 1 >= content.len)) return m;
        u8 delim = content.data[i];
        if (delim != '.' && !(delim == ')' && dl->list_cm)) return m;
        if (i + 1 == content.len) {
            m.len = i + 1;
            m.empty = 1;
        } else {
            if (content.data[i + 1] != ' ' && content.data[i + 1] != '\t') return m;
            m.len = i + 2;
        }
        m.ordered = 1;
        m.delim = delim;
        m.digits = (u8)i;
        m.is_one = (u8)(i == 1 && content.data[0] == '1');
    }
    if (dl->list_cm) {
        isize j = m.len;
        while (j < content.len && (content.data[j] == ' ' || content.data[j] == '\t')) j += 1;
        m.empty = j == content.len;
    }
    return m;
}

static u8 list_partial_indent(String line, isize marker_start, isize marker_len, b32 lead_tab) {
    if (lead_tab) return 4;
    isize i = marker_start + marker_len;
    if (line.data[i - 1] == '\t') return 4;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) {
        if (line.data[i] == '\t') return 4;
        i += 1;
    }
    if (i == line.len) i = marker_start + marker_len;
    return (u8)(i < 4 ? i : 4);
}

typedef struct { u8 indent; IndentCursor content; } CmListStart;

static CmListStart cm_list_start(String line, IndentCursor base,
                                 isize marker_off, ListMarker m) {
    isize core = m.ordered ? m.digits + 1 : 1;
    isize sep = marker_off + core;
    if (base.column == 0 && !base.partial_tab && !m.empty && sep + 1 < line.len &&
        line.data[sep] == ' ' && line.data[sep + 1] != ' ' &&
        line.data[sep + 1] != '\t') {
        isize k = base.off;
        while (k < marker_off && line.data[k] == ' ') k += 1;
        if (k == marker_off) {
            isize n = sep + 1 - base.off;
            base.off += n;
            base.column += n;
            return (CmListStart){(u8)n, base};
        }
    }
    IndentCursor cur = base;
    cm_cursor_bytes(&cur, line.data, line.len, marker_off - cur.off);
    cm_cursor_bytes(&cur, line.data, line.len, core);
    IndentCursor all = cur;
    cm_cursor_indent(&all, line.data, line.len);
    isize pad = all.column - cur.column;
    if (!m.empty && pad <= 4) cur = all;
    else if (pad > 0) (void)cm_cursor_columns(&cur, line.data, line.len, 1);
    isize indent = cur.column - base.column;
    if (pad == 0) indent += 1; // marker-only, no physical padding to consume
    return (CmListStart){(u8)indent, cur};
}

static isize fence_run_end(String line, isize first) {
    u8 marker = line.data[first];
    isize i = first + 1;
    while (line.len - i >= 8 && load8(line.data + i) == BCAST(marker)) i += 8;
    while (i < line.len && line.data[i] == marker) i += 1;
    return i;
}

static isize fence_opener(String content, const ParseRules *d) {
    if (!d->fenced_code || content.len == 0) return 0;
    u8 c = content.data[0];
    if (c != '`' && c != '~') return 0;
    isize i = fence_run_end(content, 0);
    if (i < 3) return 0;
    if (c == '`') {
        isize j = i;
        while (j < content.len && content.data[j] != '`') j += 1;
        if (j < content.len) return 0;
    }
    return i;
}

static int paragraph_interrupts(String content, isize indent, b32 lead_tab,
                                const u8 *d, isize abs_cs, isize le,
                                const ParseRules *dl, ParagraphContext context) {
    if (!content.len) return 0;
    // Markdown's root paragraphs yield only to what their own loop checks.
    if (context == PARA_ROOT && !dl->para_interrupt_cm) return 0;
    if (indent >= 4 || (context == PARA_ROOT && lead_tab)) return 0;

    u8 f = content.data[0];
    if (context != PARA_MD_QUOTE) {
        ListMarker m = list_marker(content, dl);
        if (m.len) {
            if (context == PARA_LAZY) return 1;
            isize i = m.len;
            while (i < content.len && (content.data[i] == ' ' || content.data[i] == '\t')) i += 1;
            if (i < content.len && (!m.ordered || m.is_one)) return 1;
        }
        if (f == '>') return 1;
        if (f == '#') { int lvl; isize hs, he; if (atx(content, &lvl, &hs, &he, dl)) return 1; }
        if (dl->html_block_cm && f == '<' && html_block_type_cm(content, 1)) return 1;
    }
    if ((f == '-' || f == '*' || f == '_') && is_hr(d, abs_cs, le)) return 1;
    return fence_opener(content, dl) != 0;
}

static inline b32 starts_math(String s) { return s.len > 1 && s.data[0] == '$' && s.data[1] == '$'; }

// The `$$` closing the math block opened at `p` on the line ending at `le`, or 0.
// It is the next `$$`, as in a paragraph, and must end its line. A line that starts
// with `$$` is where any search before it stopped, so all of them take linear time.
static __attribute__((noinline)) isize math_block_close(String input, const u64 *nl, const Container *stk, int depth,
                                                        isize p, isize le, const ParseRules *dl) {
    const u8 *d = input.data;
    isize n = input.len, from = p + 2, hi = depth ? le : n;
    for (;;) {
        isize c = math_dollar(d, from, hi, 1);
        if (c < hi) {
            isize end = c < le ? le : depth ? hi : block_line_end(nl, c, n);
            if (c + 2 != end && !is_blank((String){(u8 *)d + c + 2, end - c - 2})) return 0;
            return c < le && is_blank((String){(u8 *)d + p + 2, c - p - 2}) ? 0 : c;
        }
        if (hi >= n) return 0;
        from = hi + 1;
        hi = block_line_end(nl, from, n);
        String line = {(u8 *)d + from, hi - from};
        IndentCursor cur = {0};
        int matched = dl->indent_cm ? match_prefix_cm(stk, depth, line, &cur) : match_prefix(stk, depth, line, &cur.off);
        from += cur.off;
        // As in code_block: only a blank line may leave out list indentation.
        if (matched < depth && (next_quote(stk, matched, depth) < depth ||
                                !is_blank((String){(u8 *)d + from, hi - from}))) return 0;
    }
}

typedef struct {
    MmNode *node;
    String pending, ender;
    int depth, type;
} OpenHtmlBlock;

static void emit_html_line(Emit *e, MmNode *html, String line) {
    b32 first = node_total(e) == node_index(e->a, html) + 1;
    emit_one(e, line, (u8)MM_NODE_TEXT, first ? (u8)MM_JOIN_NONE : (u8)MM_JOIN_NL);
}

static void close_container_html(Emit *e, MmNode *html, String pending, b32 final_blank) {
    emit_html_line(e, html, pending);
    if (final_blank) emit_one(e, (String){0}, MM_NODE_TEXT, MM_JOIN_NL);
    html->block_end = (u32)(pending.data - e->doc + pending.len);
    node_close(e, html);
}

static __attribute__((noinline)) b32 container_html_line(Emit *e, String rest, int matched,
    const Container *stk, OpenHtmlBlock *html) {
    b32 blank = is_blank(rest);
    if ((blank && html->type >= 6) || (matched < html->depth &&
        (!blank || next_quote(stk, matched, html->depth) < html->depth))) {
        close_container_html(e, html->node, html->pending, html->type <= 5 && is_blank(html->pending));
        html->node = NULL;
        return 0;
    }
    emit_html_line(e, html->node, html->pending);
    html->pending = rest;
    b32 done = html->type == 1 ? line_has_rawtext_close(rest)
        : (html->type >= 2 && html->type <= 5 && line_has_ender(rest, html->ender));
    if (done) {
        close_container_html(e, html->node, rest, 0);
        html->node = NULL;
    }
    return 1;
}

typedef struct {
    MmNode *node;
    int depth;
    int count;          // marker run length; zero means a custom block
    u8 marker;
    isize indent;       // opener indent removed from content lines
    isize math_close;   // offset of a math block's closing `$$`, else zero
    b32 has_line;
} OpenFence;

typedef struct {
    MmNode *node;
    int blanks;
    isize blank_offset;
    b32 blank_at_root;
    b32 has_line;
} OpenIndentedCode;

static u8 code_line_join(Emit *e, b32 *has_line, int spaces) {
    u8 join = *has_line ? MM_JOIN_NL : MM_JOIN_NONE;
    *has_line = 1;
    if (!spaces) return join;
    if (join != MM_JOIN_NONE) emit_one(e, (String){0}, MM_NODE_TEXT, join);
    while (spaces-- > 0) emit_one(e, (String){0}, MM_NODE_TEXT, MM_JOIN_SPACE);
    return MM_JOIN_NONE;
}

static isize fence_closer(String line, isize k, const OpenFence *fence) {
    isize i = k + 1;
    if (fence->count) {
        if (k >= 4) return -1;
        i = fence_run_end(line, k);
        if (i - k < fence->count) return -1;
    }
    for (; i < line.len; i += 1) {
        u8 c = line.data[i];
        if (c != ' ' && c != '\t') return -1;
    }
    return i;
}

static void close_fence(Emit *e, OpenFence *fence, u32 end) {
    if (!fence->node) return;
    fence->node->block_end = end;
    node_close(e, fence->node);
    fence->node = NULL;
}

static __attribute__((noinline)) void finish_indented(Emit *e, OpenIndentedCode *code, u32 next) {
    code->node->block_end = before_line_ending(e->doc, code->blanks ? (u32)code->blank_offset : next);
    node_close(e, code->node);
    code->node = NULL;
    code->blanks = 0;
}

static inline void close_indented(Emit *e, OpenIndentedCode *code, isize next) {
    if (code->node) finish_indented(e, code, (u32)next);
}

typedef struct {
    MmNode *node;
    Seg *segments;      // source slices for all paragraphs, reused across blocks
    isize count;
    isize first;
} ParagraphState;

// Does this line's `$$` close a display formula in the paragraph? Only the
// inline resolver knows which earlier dollars belong to code, URLs, etc.
// Probe through the marker in unused arena space. After a match the next
// probe starts just past it, so a long paragraph is scanned only once here.
static __attribute__((noinline)) int math_open(ParagraphState *para, isize *at, isize pos,
        String input, Emit *e, Arena *scratch, const u64 *sp, const u64 *nl, const u64 *wsnl,
        const ParseRules *dl) {
    isize first = *at > para->first ? *at : para->first;
    Seg *seg = para->segments + first;
    Seg saved = *seg;
    u32 skip = first > para->first ? 2 : 0;
    isize start = (isize)seg->off + skip;
    isize open = math_dollar(input.data, start, pos, 1);
    if (open >= pos) return 0;
    if (bits_next(sp, start, open) == open && math_dollar(input.data, open + 2, pos, 1) == pos) {
        Seg last = para->segments[para->count - 1];
        if (is_blank((String){input.data + open + 2, (isize)last.off + last.len - open - 2})) return 0;
        *at = para->count;
        return 1;
    }
    seg->off += skip;
    seg->len -= skip;
    para->segments[para->count] = (Seg){(u32)pos, 2};
    Arena arena = *e->a;
    Emit probe = *e;
    probe.a = &arena;
    MmNode node = {0};
    resolve_segs(&probe, &node, input, para->segments, first, para->count + 1 - first,
                 1, &arena, scratch, sp, nl, wsnl, dl);
    *seg = saved;
    if (arena.oom || scratch->oom) { e->a->oom = 1; return 0; }
    const MmNode *nodes = (const MmNode *)arena.base;
    for (isize i = e->n; i < probe.n; i = nodes[i].skip) {
        if (nodes[i].type == MM_NODE_MATH && nodes[i].level && nodes[i].skip == probe.n) {
            *at = para->count;
            return 1;
        }
    }
    return 0;
}

static inline isize quote_text_start(const u8 *d, isize p, isize n) {
    isize i = p;
    while (i < n && i - p < 3 && d[i] == ' ') i += 1;
    if (i >= n || d[i] != '>') return -1;
    i += 1;
    if (i < n && d[i] == ' ') i += 1;
    return i < n && char_is_alpha(d[i]) ? i : -1;
}

static inline void paragraph_extend(ParagraphState *paragraph, isize end) {
    Seg *last = &paragraph->segments[paragraph->count - 1];
    last->len = (u32)(end - last->off);
}

// Split cells before parsing inlines: even a pipe inside backticks is structural.
typedef struct {
    String line;
    isize start, end;
} PipeRow;

static isize pipe_boundary(String s, isize start) {
    for (isize i = start; i < s.len; i++) {
        if (s.data[i] != '|') continue;
        isize j = i;
        while (j > start && s.data[j - 1] == '\\') j--;
        if (!((i - j) & 1)) return i;
    }
    return s.len;
}

static PipeRow pipe_row(String line) {
    line = str_trim(line);
    isize start = line.len > 1 && line.data[0] == '|';
    isize end = pipe_boundary(line, start);
    return (PipeRow){line, start, end};
}

static String pipe_take(PipeRow *r) {
    String cell = str_trim((String){r->line.data + r->start, r->end - r->start});
    r->start = r->end + 1;
    r->end = pipe_boundary(r->line, r->start);
    return cell;
}

static __attribute__((noinline)) void pipe_emit_row(Emit *e, PipeRow row, isize end, PipeRow *divider, String input,
        Arena *a, Arena *scratch, const u64 *sp, const u64 *nl, const u64 *wsnl,
        const ParseRules *dl) {
    MmNode *parent = node_create(e, MM_NODE_TABLE_ROW);
    if (!parent) return;
    parent->text_off = (u32)(row.line.data - input.data);
    parent->block_end = (u32)end;
    while (row.start < row.line.len) {
        String value = pipe_take(&row);
        MmNode *cell = node_create(e, MM_NODE_TABLE_CELL);
        if (!cell) break;
        cell->text_off = (u32)(value.data - input.data);
        cell->block_end = cell->text_off + (u32)value.len;
        if (divider) {
            String rule = pipe_take(divider);
            b32 left = rule.data[0] == ':', right = rule.data[rule.len - 1] == ':';
            cell->level = left ? (right ? MM_TABLE_ALIGN_CENTER : MM_TABLE_ALIGN_LEFT)
                               : (right ? MM_TABLE_ALIGN_RIGHT : MM_TABLE_ALIGN_DEFAULT);
        }
        if (value.len) table_cell_inline(e, cell, input, value, a, scratch, sp, nl, wsnl, dl);
        node_close(e, cell);
    }
    node_close(e, parent);
}

static MM_PARSER_HOT int pipe_header_fits(String header, String rule, isize columns, const ParseRules *dl) {
    if (header.data[0] == '#' && atx(header, NULL, NULL, NULL, dl)) return 0;
    PipeRow head = pipe_row(header);
    if (!head.start && head.end == head.line.len && rule.data[0] != '|' && rule.data[rule.len - 1] != '|') return 0;
    isize boundary = head.end;
    while (--columns) {
        if (boundary + 1 >= head.line.len) return 0;
        boundary = pipe_boundary(head.line, boundary + 1);
    }
    return head.line.len && boundary + 1 >= head.line.len;
}

static __attribute__((noinline)) int pipe_table_fits(String header, String rule, const ParseRules *dl) {
    isize columns = mm_pipe_columns(rule);
    return columns && pipe_header_fits(header, rule, columns, dl);
}

static __attribute__((noinline)) isize pipe_table(Emit *e, String header, String rule,
        String input, isize pos, const Container *stk, int depth, Arena *a, Arena *scratch,
        const u64 *sp, const u64 *nl, const u64 *wsnl, const ParseRules *dl) {
    PipeRow head = pipe_row(header);
    MmNode *table = node_create(e, MM_NODE_TABLE);
    if (!table) return pos;
    ParseRules table_rules = *dl;
    u8 table_escapee[256];
    __builtin_memcpy(table_escapee, dl->escapee, sizeof(table_escapee));
    table_escapee['|'] = 1;
    table_rules.escapee = table_escapee;
    table_rules.table_cell = 1;
    PipeRow divider = pipe_row(rule);
    pipe_emit_row(e, head, header.data - input.data + header.len, &divider, input, a, scratch, sp, nl, wsnl, &table_rules);
    while (pos < input.len && !a->oom && !scratch->oom) {
        isize end = block_line_end(nl, pos, input.len);
        String line = {input.data + pos, end - pos};
        IndentCursor cur = {0};
        if (depth && (dl->indent_cm ? match_prefix_cm(stk, depth, line, &cur)
                                    : match_prefix(stk, depth, line, &cur.off)) != depth) break;
        isize column = cur.column;
        cm_cursor_indent(&cur, line.data, line.len);
        if (cur.column - column >= 4) break;
        String text = {line.data + cur.off, line.len - cur.off};
        PipeRow body = pipe_row(text);
        if (!body.start && body.end == body.line.len) break;
        u8 first = text.data[0];
        if (first == '>' || (first == '<' && (dl->html_block_cm ? html_block_type_cm(text, 0)
                                            : is_html_block_start(text.data, 0, text.len)))) break;
        if (fence_opener(text, dl)) break;
        if ((dl->inline_mask & IM_MATH) && starts_math(text) &&
            math_block_close(input, nl, stk, depth, text.data - input.data, end, dl) > end) break;
        if (first == '#' && atx(text, NULL, NULL, NULL, dl)) break;
        if (first == '[' && dl->link_cm) {
            CmRefLocated ref;
            if (scan_ref_def_located(input, pos, cur.off, nl, stk, depth, scratch, dl, &ref, NULL)) break;
        } else if (first == '[') {
            String id, url, title; int used_next;
            if (parse_link_def_md(text, (String){0}, &id, &url, &title, &used_next)) break;
        }
        if ((first == '-' || first == '+' || first == '*' || (first >= '0' && first <= '9')) &&
            list_marker(text, dl).len) break;
        pipe_emit_row(e, body, end, NULL, input, a, scratch, sp, nl, wsnl, &table_rules);
        pos = end < input.len ? end + 1 : end;
    }
    table->text_off = (u32)(header.data - input.data);
    table->block_end = before_line_ending(input.data, (u32)pos);
    node_close(e, table);
    return pos;
}

// Validate the delimiter before walking back through a potentially long line.
// Only detach the paragraph's last line when it matches the column count.
static __attribute__((noinline)) String paragraph_table_header(ParagraphState *paragraph, const u8 *d,
                                                               String rule, const ParseRules *dl) {
    if (rule.data[0] == '-') {
        if (setext_underline(rule)) return (String){0};
        if (dl->para_interrupt_cm && (rule.data[1] == ' ' || rule.data[1] == '\t')) return (String){0};
    }
    isize columns = mm_pipe_columns(rule);
    if (!columns) return (String){0};
    Seg *last = &paragraph->segments[paragraph->count - 1];
    isize off = last->off, end = off + last->len, start = end;
    while (start > off && d[start - 1] != '\n') start -= 1;
    // A one-line paragraph was already compared with the line after it.
    if (start == off && paragraph->count - 1 == paragraph->first) return (String){0};
    String header = str_trim((String){(u8 *)d + start, end - start});
    if (!header.len || !pipe_header_fits(header, rule, columns, dl)) return (String){0};
    if (start == off) paragraph->count -= 1;
    else last->len = (u32)(start - 1 - off);
    return header;
}

static MmNode *parse_doc(Emit *e, String input, isize lines, const u64 *nl, const u64 *stop,
                           const u64 *doc_sp, const u64 *wsnl,
                           Arena *a, Arena *scratch, const ParseRules *dl, b32 tables) {
    const u8 *d = input.data;
    isize n = input.len;
    MmNode *doc = node_create(e, MM_NODE_DOC);
    if (!doc) return NULL;

    ParagraphState paragraph = {0};
    paragraph.segments = arena_alloc_tail_array_nozero(a, lines + 1, sizeof(Seg));
    if (!paragraph.segments) return doc;

    Container stk[CONT_MAX];
    int depth = 0;
    OpenIndentedCode indented = {0};
    OpenFence fence = {0};
    OpenHtmlBlock html = {0};
    b32 indent_cm = dl->indent_cm;

// Delay inline emission so a setext underline can turn the open paragraph into a heading in place.
#define FINISH_PARA(lvl) do { \
    if (paragraph.node) { \
        if (lvl) { paragraph.node->type = MM_NODE_HEADING; paragraph.node->level = (u8)(lvl); } \
        resolve_segs(e, paragraph.node, input, paragraph.segments, paragraph.first, paragraph.count - paragraph.first, 1, \
                     a, scratch, doc_sp, nl, wsnl, dl); \
        node_close(e, paragraph.node); paragraph.node = NULL; \
    } \
} while (0)
#define FLUSH_PARA() FINISH_PARA(0)
#define SETEXT_PARA(lvl, end) do { \
    block_extent(paragraph.node, paragraph.segments[paragraph.first].off, end); \
    FINISH_PARA(lvl); \
} while (0)

    // The container stack cannot change between setext lookahead and the next line.
    isize memo_pos = -1, memo_off = 0;
    int memo_matched = 0;
    IndentCursor memo_cursor = {0};

    CloseSeeks close_seeks; // cleared at the first HTML block: short documents feel its size
    b32 close_seeks_ready = 0;
    b32 math = (dl->inline_mask & IM_MATH) != 0;
    isize math_at = 0;
    isize pos = 0;
    String table_header, table_rule;
    isize table_next;
    u32 raw_end = 0;
    while (pos < n) {
        int raw_popped = 0;
        if (a->oom || scratch->oom) break;
        if (d[pos] == '\n' && !depth && !paragraph.node && !fence.node && !html.node && !indented.node) {
            pos += 1;
            continue;
        }
        isize le = bits_next(nl, pos, n);
        String line = {(u8 *)d + pos, le - pos};
        isize adv = le < n ? le + 1 : n;

        isize off = 0;
        IndentCursor cursor;
        b32 cursor_live = 0;
        int matched = 0;
        String rest = line;
        isize rbase, rcs, rcol, abs_cs;
        b32 rcs_tab;
        String content;
        u8 f0;
        if (depth == 0 && !fence.node && !html.node && line.len && char_is_alpha(line.data[0])) {
            memo_pos = -1;
            close_indented(e, &indented, pos);
            rbase = abs_cs = pos;
            rcs = rcol = 0;
            rcs_tab = 0;
            content = line;
            f0 = line.data[0];
            goto ordinary_line;
        }
        if (depth > 0) {
            if (pos == memo_pos) {
                matched = memo_matched;
                off = memo_off;
                if (indent_cm) { cursor = memo_cursor; cursor_live = 1; }
            } else if (indent_cm) {
                cursor = (IndentCursor){0};
                cursor_live = 1;
                matched = match_prefix_cm(stk, depth, line, &cursor);
                off = cursor.off;
            } else {
                matched = match_prefix(stk, depth, line, &off);
            }
        }
        memo_pos = -1;
        rest = (String){line.data + off, line.len - off};

        if (html.node) {
            if (container_html_line(e, rest, matched, stk, &html)) { pos = adv; continue; }
            if (html.type <= 5 && matched < html.depth) {
                raw_popped = depth;
                raw_end = before_line_ending(d, (u32)pos);
            }
        }

        if (fence.node) {
            if (matched >= fence.depth) {
                b32 last = fence.math_close && le > fence.math_close;
                if (last) {
                    rest.len = d + fence.math_close - rest.data;
                    if (is_blank(rest)) {
                        close_fence(e, &fence, (u32)le);
                        pos = adv; continue;
                    }
                }
                isize k = 0;
                while (k < rest.len && rest.data[k] == ' ') k += 1;
                if (!fence.math_close && k < 4) {
                    isize kb = k, kcol = k;
                    if (indent_cm && fence.count &&
                        ((cursor_live && cursor.partial_tab) || (k < rest.len && rest.data[k] == '\t'))) {
                        IndentCursor lead = cursor_live ? cursor : (IndentCursor){0};
                        isize lead0 = lead.column;
                        cm_cursor_indent(&lead, line.data, line.len);
                        kb = lead.off - (isize)(rest.data - line.data);
                        kcol = lead.column - lead0;
                    }
                    if (kcol < 4 && kb < rest.len && rest.data[kb] == fence.marker) {
                        isize end = fence_closer(rest, kb, &fence);
                        if (end >= 0) {
                            close_fence(e, &fence, (u32)(rest.data - d + end));
                            pos = adv; continue;
                        }
                    }
                }
                if (rest.len == 0) {
                    emit_one(e, (String){0}, MM_NODE_TEXT, code_line_join(e, &fence.has_line, 0));
                    pos = adv;
                    continue;
                }
                isize ded = k < fence.indent ? k : fence.indent;
                int residual = 0;
                if (fence.count && indent_cm &&
                    ((cursor_live && cursor.partial_tab) ||
                     (ded < fence.indent && ded < rest.len && rest.data[ded] == '\t'))) {
                    IndentCursor code = cursor_live ? cursor : (IndentCursor){0};
                    for (isize col = 0; col < fence.indent; col += 1)
                        if (!cm_cursor_columns(&code, line.data, line.len, 1)) break;
                    residual = code.partial_tab;
                    ded = code.off - (isize)(rest.data - line.data) + (residual ? 1 : 0);
                }
                u8 join = code_line_join(e, &fence.has_line, residual);
                emit_one(e, (String){rest.data + ded, rest.len - ded}, (u8)MM_NODE_TEXT, join);
                if (last) close_fence(e, &fence, (u32)le);
                pos = adv;
                continue;
            }
            if (is_blank(rest) &&
                next_quote(stk, matched, fence.depth) >= fence.depth) {
                // A blank may omit list indentation but must still match the surrounding blockquotes.
                emit_one(e, (String){0}, MM_NODE_TEXT, code_line_join(e, &fence.has_line, 0));
                pos = adv;
                continue;
            }
            raw_popped = depth;
            raw_end = before_line_ending(d, (u32)pos);
            close_fence(e, &fence, raw_end);
        }

        if (is_blank(rest)) {
            FLUSH_PARA();
            int target = next_quote(stk, matched, depth);
            if (target < depth) {
                cont_pop_to(e, stk, &depth, target, (u32)pos, raw_end);
                close_indented(e, &indented, pos);
            } else if (indented.node) {
                if (indented.blanks == 0) { indented.blank_offset = pos; indented.blank_at_root = depth == 0; }
                indented.blanks += 1;
            }
            if (indent_cm) {
                for (int k = 0; k < depth; k += 1) {
                    if (stk[k].kind == C_ITEM && matched <= k &&
                        node_total(e) == node_index(e->a, stk[k].node) + 1)
                        stk[k].empty_blank_break = 1;
                    if (stk[k].kind != C_LIST) continue;
                    int in_quote = 0;
                    for (int q = k + 1; q < matched; q += 1)
                        if (stk[q].kind == C_QUOTE) { in_quote = 1; break; }
                    if (!in_quote) stk[k].blank_pending = 1;
                }
            } else {
                for (int k = depth - 1; k >= 0; k -= 1) {
                    if (stk[k].kind == C_LIST) { stk[k].blank_pending = 1; break; }
                }
            }
            pos = adv;
            continue;
        }

        if (indent_cm) {
            for (int k = 0; k < matched; k += 1) {
                if (stk[k].kind != C_ITEM || !stk[k].empty_blank_break) continue;
                cursor = (IndentCursor){0};
                matched = match_prefix_cm(stk, k, line, &cursor);
                off = cursor.off;
                rest = (String){line.data + off, line.len - off};
                break;
            }
        }

        if (matched < depth) {
            Container *uc = &stk[matched];
            isize cs0 = 0;
            b32 cs0_tab = 0;
            while (cs0 < rest.len && (rest.data[cs0] == ' ' || rest.data[cs0] == '\t')) {
                cs0_tab |= rest.data[cs0] == '\t';
                cs0 += 1;
            }
            String c0 = {rest.data + cs0, rest.len - cs0};
            isize cs0col = cs0;
            if (indent_cm && cs0_tab) {
                IndentCursor lead = cursor;
                cm_cursor_bytes(&lead, line.data, line.len,
                                (isize)(c0.data - line.data) - lead.off);
                cs0col = lead.column - cursor.column;
            }
            ListMarker mk = c0.len ? list_marker(c0, dl) : (ListMarker){0};
            int sibling = uc->kind == C_ITEM && mk.len && !is_hr(d, (isize)(c0.data - d), le);
            if (sibling && indent_cm && cs0col > 3) sibling = 0;
            if (sibling && dl->list_cm) {
                const MmNode *ln = stk[matched - 1].node;
                if (((ln->aux & MM_AUX_ORDERED) != 0) != (mk.ordered != 0) ||
                    (u8)ln->level != mk.delim) sibling = 0;
            }
            if (indent_cm) list_resolve_blank(e, stk, depth, matched, sibling);
            if (sibling) {
                u8 partial_indent = indent_cm ? 4 : list_partial_indent(rest, cs0, mk.len, cs0_tab);
                FLUSH_PARA();
                cont_pop_to(e, stk, &depth, matched, (u32)pos, raw_end);
                if (raw_popped) raw_container_break(stk, depth, &raw_popped, (u32)pos);
                close_indented(e, &indented, pos);
                Container *lc = &stk[depth - 1];
                if (lc->blank_pending) { lc->node->aux |= MM_AUX_LOOSE; lc->blank_pending = 0; }
                MmNode *item = node_create(e, MM_NODE_LIST_ITEM);
                if (!item) { pos = adv; continue; }
                item->text_off = (u32)(c0.data - d);
                if (indent_cm) {
                    CmListStart start = cm_list_start(line, cursor, (isize)(c0.data - line.data), mk);
                    stk[depth++] = (Container){C_ITEM, 0, partial_indent, start.indent, 0, item};
                    cursor = start.content;
                    cursor_live = 1;
                } else {
                    stk[depth++] = (Container){C_ITEM, 0, partial_indent, 0, 0, item};
                }
                if (mk.empty) { pos = adv; continue; }
                rest = indent_cm ? (String){line.data + cursor.off, line.len - cursor.off}
                                 : (String){c0.data + mk.len, c0.len - mk.len};
                goto item_content;
            }
            isize c0_abs = (isize)(c0.data - d);
            ParagraphContext context = uc->kind == C_QUOTE && !dl->para_interrupt_cm
                ? PARA_MD_QUOTE : PARA_LAZY;
            int ends_para = paragraph_interrupts(c0, cs0col, cs0_tab, d, c0_abs, le, dl, context);
            if (math && paragraph.node && cs0col < 4 && starts_math(c0)) {
                int target = matched;
                while (target > 0 && stk[target - 1].kind == C_LIST) target--;
                ends_para = math_block_close(input, nl, stk, target, c0_abs, le, dl) > le &&
                            !math_open(&paragraph, &math_at, c0_abs, input, e, scratch, doc_sp, nl, wsnl, dl);
            }
            if (paragraph.node && !ends_para) {
                isize s0 = (isize)(c0.data - d);
                paragraph.segments[paragraph.count++] = (Seg){(u32)s0, (u32)(le - s0)};
                pos = adv;
                continue;
            }
            FLUSH_PARA();
            int target = matched;
            while (target > 0 && stk[target - 1].kind == C_LIST) target--;
            cont_pop_to(e, stk, &depth, target, (u32)pos, raw_end);
            close_indented(e, &indented, pos);
        }

        if (indent_cm) {
            if (matched == depth) list_resolve_blank(e, stk, depth, matched, 0);
        } else {
            for (int k = 0; k < depth; k += 1) {
                if (stk[k].kind == C_LIST && stk[k].blank_pending) {
                    stk[k].node->aux |= MM_AUX_LOOSE;
                    stk[k].blank_pending = 0;
                }
            }
        }

    open_quotes:;
        for (;;) {
            if (rest.len == 0 || (rest.data[0] != ' ' && rest.data[0] != '\t' && rest.data[0] != '>')) break;
            if (depth >= CONT_MAX) break;
            int q;
            if (rest.data[0] == '>' && (!indent_cm || rest.len == 1 || rest.data[1] != '\t')) {
                q = 1 + (rest.len > 1 && rest.data[1] == ' ');
                if (indent_cm) {
                    if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
                    cursor.off += q;
                    cursor.column += q;
                }
            } else if (indent_cm) {
                if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
                q = scan_quote_cm(&cursor, line.data, line.len);
            } else {
                q = scan_quote(rest, 0);
            }
            if (q == 0) break;
            FLUSH_PARA();
            close_indented(e, &indented, pos);
            if (indent_cm) rest = (String){line.data + cursor.off, line.len - cursor.off};
            else rest = (String){rest.data + q, rest.len - q};
            u32 marker = (u32)(rest.data - d - 1 - (rest.data[-1] != '>'));
            MmNode *bq = node_create(e, MM_NODE_BLOCKQUOTE);
            if (!bq) break;
            bq->text_off = marker;
            if (raw_popped) raw_container_break(stk, depth, &raw_popped, (u32)pos);
            stk[depth++] = (Container){C_QUOTE, 0, 0, 0, 0, bq};
        }

        rbase = (isize)(rest.data - d);
        rcs = 0;
        while (rcs < rest.len && rest.data[rcs] == ' ') rcs += 1;
        rcol = rcs;
        rcs_tab = 0;
        if (indent_cm && ((cursor_live && cursor.partial_tab) ||
                          (rcs < rest.len && rest.data[rcs] == '\t'))) {
            if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
            if (!cursor.partial_tab) {
                isize col = cursor.column + rcs;
                while (rcs < rest.len && (rest.data[rcs] == ' ' || rest.data[rcs] == '\t')) {
                    col += rest.data[rcs] == '\t' ? 4 - (col & 3) : 1;
                    rcs += 1;
                }
                rcol = col - cursor.column;
            } else {
                IndentCursor content_cursor = cursor;
                cm_cursor_indent(&content_cursor, line.data, line.len);
                rcs = content_cursor.off - cursor.off;
                rcol = content_cursor.column - cursor.column;
            }
            rcs_tab = 1;
        } else if (!indent_cm && rcs < rest.len && rest.data[rcs] == '\t') {
            rcs_tab = 1;
            while (rcs < rest.len && (rest.data[rcs] == ' ' || rest.data[rcs] == '\t')) {
                rcol += rest.data[rcs] == '\t' ? 4 - (rcol & 3) : 1;
                rcs += 1;
            }
        }
        if (rcs >= rest.len) {
            FLUSH_PARA(); pos = adv; continue;
        }
        abs_cs = rbase + rcs;
        content = (String){rest.data + rcs, rest.len - rcs};

        if (rcs > 0 && !paragraph.node) {
            if (rcol >= 4) {
                if (!indented.node) {
                    indented.node = node_create(e, MM_NODE_CODE_BLOCK);
                    if (!indented.node) { pos = adv; continue; }
                    indented.has_line = 0;
                    indented.node->text_off = (u32)(rbase + (cursor_live && cursor.partial_tab));
                }
                isize bp = indented.blank_offset;
                while (indented.blanks > 0) {
                    int spaces = 0;
                    if (indent_cm && indented.blank_at_root) {
                        isize be = block_line_end(nl, bp, n);
                        isize w = 0;
                        for (isize q = bp; q < be; q += 1) w += d[q] == '\t' ? 4 - (w & 3) : 1;
                        if (w > 4) spaces = (int)(w - 4);
                        bp = be < n ? be + 1 : n;
                    }
                    u8 join = code_line_join(e, &indented.has_line, spaces);
                    if (join != MM_JOIN_NONE || !spaces) emit_one(e, (String){0}, MM_NODE_TEXT, join);
                    indented.blanks -= 1;
                }
                isize j;
                int residual = 0;
                if (!rcs_tab) {
                    j = rbase + 4;
                } else if (indent_cm) {
                    if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
                    IndentCursor code_cursor = cursor;
                    if (!code_cursor.partial_tab && (code_cursor.column & 3) == 0 &&
                        code_cursor.off < line.len && line.data[code_cursor.off] == '\t') {
                        code_cursor.off += 1;
                        code_cursor.column += 4;
                    } else {
                        (void)cm_cursor_columns(&code_cursor, line.data, line.len, 4);
                    }
                    residual = code_cursor.partial_tab;
                    j = pos + code_cursor.off + (residual ? 1 : 0);
                } else {
                    j = rbase + indent_unit(d, rbase, n);
                }
                u8 join = code_line_join(e, &indented.has_line, residual);
                emit_one(e, (String){(u8 *)d + j, le - j}, (u8)MM_NODE_TEXT, join);
                // Root code needs no container matching. Leave blank lines
                // to the pending-blank and trailing-trim logic.
                while (!depth && adv < n && !a->oom) {
                    isize width = indent_unit(d, adv, n);
                    if (!width) break;
                    isize end = block_line_end(nl, adv, n);
                    isize start = adv + width;
                    if (is_blank((String){(u8 *)d + start, end - start})) break;
                    emit_slice_node(e, (u32)start, (u32)(end - start), MM_NODE_TEXT, MM_JOIN_NL, 0);
                    adv = end < n ? end + 1 : n;
                }
                pos = adv;
                continue;
            }
        }
        close_indented(e, &indented, pos);

        static const u8 block_initial[256] = {
            ['`'] = 1, ['~'] = 1, ['{'] = 1, ['<'] = 1, ['['] = 1,
            ['='] = 1, ['-'] = 1, ['*'] = 1, ['_'] = 1, ['+'] = 1, ['#'] = 1,
            ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1,
            ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
        };
        f0 = content.data[0];
        if (paragraph.node && tables && rcol < 4 && (f0 == '|' || f0 == ':' || f0 == '-')) {
            table_rule = str_trim_right(content);
            table_header = paragraph_table_header(&paragraph, d, table_rule, dl);
            if (table_header.len) {
                table_next = adv;
                goto table;
            }
        }
        if (!block_initial[f0]) {
            if (!math || rcol >= 4 || !starts_math(content)) goto ordinary_line;
            isize close = math_block_close(input, nl, stk, depth, abs_cs, le, dl);
            // Inside a paragraph `$$` may close display math, and `$$x$$` is display math.
            if (paragraph.node && (close < le ||
                math_open(&paragraph, &math_at, abs_cs, input, e, scratch, doc_sp, nl, wsnl, dl)))
                close = 0;
            if (!close && paragraph.node && !depth) goto paragraph_line; // its loop checks for underlines
            if (!close) goto ordinary_line;
            FLUSH_PARA();
            MmNode *node = node_create(e, MM_NODE_MATH_BLOCK);
            if (node) {
                node->text_off = (u32)abs_cs;
                if (close < le) {
                    emit_slice_node(e, (u32)(abs_cs + 2), (u32)(close - abs_cs - 2), MM_NODE_TEXT, MM_JOIN_NONE, 0);
                    node->block_end = (u32)le;
                    node_close(e, node);
                    pos = adv;
                    continue;
                }
                // In Markdown the padding after a list marker is not the opener's own.
                b32 padded = !indent_cm && matched < depth && stk[depth - 1].kind == C_ITEM;
                fence = (OpenFence){.node = node, .depth = depth, .count = 2,
                                    .indent = padded ? 0 : rcol, .math_close = close};
                String text = {(u8 *)d + abs_cs + 2, le - abs_cs - 2};
                if (text.len && !is_blank(text)) emit_one(e, text, MM_NODE_TEXT, code_line_join(e, &fence.has_line, 0));
                if (!depth && !rcol) {
                    // The closing offset is known. No prefixes or indentation to strip.
                    while (adv <= close && !a->oom) {
                        isize end = block_line_end(nl, adv, n);
                        String body = {(u8 *)d + adv, (end < close ? end : close) - adv};
                        if (end < close || !is_blank(body))
                            emit_one(e, body, MM_NODE_TEXT, code_line_join(e, &fence.has_line, 0));
                        adv = end < n ? end + 1 : n;
                        if (end > close) close_fence(e, &fence, (u32)end);
                    }
                }
            }
            pos = adv;
            continue;
        }

        if (paragraph.node && depth > 0 && dl->para_interrupt_cm) {
            if (rcol < 4 && (f0 == '=' || f0 == '-')) {
                int lvl = setext_underline_cm(content);
                if (lvl) {
                    SETEXT_PARA(lvl, le);
                    pos = adv;
                    continue;
                }
            }
            if (!paragraph_interrupts(content, rcol, 0, d, abs_cs, le, dl, PARA_ROOT)) goto paragraph_line;
        }

        if (content.data[0] == '`' || content.data[0] == '~' || content.data[0] == '{') {
            isize count = fence_opener(content, dl);
            u8 fc = count ? content.data[0] : 0;
            isize info_s = 0, info_e = 0;
            b32 brace = 0;
            if (fc) {
                info_s = count;
                while (info_s < content.len &&
                       (content.data[info_s] == ' ' || content.data[info_s] == '\t')) info_s += 1;
                info_e = content.len;
                while (info_e > info_s &&
                       (content.data[info_e - 1] == ' ' || content.data[info_e - 1] == '\t')) info_e -= 1;
            } else if (dl->custom_block && rcs == 0 && content.data[0] == '{') {
                isize j = 1;
                while (j < content.len && (content.data[j] == ' ' || content.data[j] == '\t')) j += 1;
                brace = j == content.len;
            }
            if (fc || brace) {
                FLUSH_PARA();
                fence.node = node_create(e, fc ? MM_NODE_CODE_BLOCK : MM_NODE_CUSTOM);
                if (fence.node) {
                    fence.node->text_off = (u32)abs_cs;
                    fence.depth = depth;
                    fence.count = (int)count;
                    fence.marker = fc ? fc : '}';
                    fence.indent = fc ? rcol : 0;
                    fence.math_close = 0;
                    fence.has_line = 0;
                    if (fc) {
                        emit_link_field(e, MM_NODE_LABEL, (String){content.data + info_s, info_e - info_s}, 0);
                    }
                }
                pos = adv;
                continue;
            }
        }

        if (content.data[0] == '<' && rcs <= 3 && (depth == 0 || dl->html_block_cm)) {
            int cm_type = dl->html_block_cm ? html_block_type_cm(content, paragraph.node != NULL) : 0;
            int opens = dl->html_block_cm ? cm_type != 0 : is_html_block_start(d, abs_cs, n);
            if (opens) {
                FLUSH_PARA();
                if (depth > 0) {
                    html.node = node_create(e, MM_NODE_HTML_BLOCK);
                    if (!html.node) { pos = adv; continue; }
                    html.node->text_off = (u32)(rbase + (cursor_live && cursor.partial_tab));
                    html.node->aux = -1; // payload lives in the line children
                    html.depth = depth;
                    html.type = cm_type;
                    html.ender = html_block_ender(content);
                    html.pending = (String){rest.data, rest.len};
                    b32 end_html = cm_type == 1 ? line_has_rawtext_close(rest)
                        : (cm_type >= 2 && cm_type <= 5 && line_has_ender(rest, html.ender));
                    if (end_html) {
                        close_container_html(e, html.node, html.pending, 0);
                        html.node = NULL;
                    }
                    pos = adv;
                    continue;
                }
                isize hstart = dl->html_block_cm ? rbase : abs_cs;
                isize hpos = hstart;
                int open_at_eof = 0;
                if (!close_seeks_ready) { close_seeks = (CloseSeeks){0}; close_seeks_ready = 1; }
                isize end = scan_html_block(input, nl, hstart, content, le, &hpos, cm_type, rcs, &close_seeks, &open_at_eof);
                MmNode *html_block = node_create(e, MM_NODE_HTML_BLOCK);
                if (html_block) {
                    html_block->text_off = (u32)rbase;
                    html_block->block_end = (u32)(open_at_eof ? n : end);
                    isize cut = block_line_end(nl, hstart, end);
                    if (cut >= end && end == (isize)html_block->block_end) {
                        html_block->aux = (i16)(hstart - rbase);
                    } else {
                        html_block->aux = -1;
                        for (isize ls = hstart;;) {
                            emit_html_line(e, html_block, (String){(u8 *)d + ls, cut - ls});
                            if (cut >= end) break;
                            ls = cut + 1;
                            cut = block_line_end(nl, ls, end);
                        }
                        node_close(e, html_block);
                    }
                }
                pos = hpos;
                continue;
            }
        }

        if (dl->link_cm) {
            if (content.data[0] != '[') goto after_ref_defs;
            // Reject invalid labels before copying container continuation lines.
            for (isize at = 1; at < content.len;) {
                at = find_any4(content.data, at, content.len, '[', ']', '\\', '\\');
                if (at == content.len) break;
                if (content.data[at] == '\\') { at += 2; continue; }
                if (content.data[at] == '[' || at + 1 == content.len || content.data[at + 1] != ':')
                    goto after_ref_defs;
                break;
            }
        }
        if (dl->link_cm) {
            CmRefLocated ref;
            u8 *ref_scratch_mark = scratch->ptr;
            CmRefCache ref_cache = {0};
            if (!paragraph.node &&
                scan_ref_def_located(input, pos, abs_cs - pos, nl, stk, depth, scratch, dl, &ref, &ref_cache)) {
                FLUSH_PARA();
                MmNode *refs = node_create(e, MM_NODE_REF_DEFS);
                if (refs) refs->text_off = (u32)abs_cs;
                isize p2 = pos;
                isize next_off = 0;
                do {
                    if (refs) emit_ref_def_located(e, refs, ref, input, nl, stk, depth);
                    p2 = ref.end;
                    if (p2 >= n) break;
                    if (!depth && d[p2] != '[' && d[p2] != ' ') break;
                    if (depth) {
                        isize e2 = block_line_end(nl, p2, n);
                        String next = {(u8 *)d + p2, e2 - p2};
                        IndentCursor next_cur = {0};
                        if (match_prefix_cm(stk, depth, next, &next_cur) != depth) break;
                        isize q = next_cur.off;
                        while (q < next.len && q - next_cur.off < 4 && next.data[q] == ' ') q += 1;
                        if (q >= next.len || next.data[q] != '[') break;
                        next_off = q;
                    }
                } while (scan_ref_def_located(input, p2, next_off, nl, stk, depth, scratch, dl, &ref, &ref_cache));
                scratch->ptr = ref_scratch_mark;
                node_close(e, refs);
                pos = p2;
                continue;
            }
            scratch->ptr = ref_scratch_mark;
        }
        if (!dl->link_cm) {
            String defline = {(u8 *)d + rbase, le - rbase};
            isize lead = 0;
            while (lead < defline.len && lead < 4 && defline.data[lead] == ' ') lead += 1;
            if (lead < defline.len && defline.data[lead] == '[') {
                isize p2 = pos, next = adv;
                MmNode *refs = NULL;
                for (;;) {
                    String id, url, title, nx = md_ref_line(input, nl, next, stk, depth);
                    int used_next;
                    if (!parse_link_def_md(defline, nx, &id, &url, &title, &used_next)) break;
                    if (p2 == pos) {
                        FLUSH_PARA();
                        refs = node_create(e, MM_NODE_REF_DEFS);
                        if (refs) refs->text_off = (u32)abs_cs;
                    }
                    String last = used_next ? nx : defline;
                    isize end = last.data - d + last.len;
                    p2 = end < n ? end + 1 : n;
                    MmNode *def = node_create(e, MM_NODE_REF_DEF);
                    if (def) {
                        e->ref_def_count++;
                        emit_link_fields(e, url, title, id);
                        block_extent(def, id.data - d - 1, end);
                        refs->block_end = def->block_end;
                        node_close(e, def);
                    }
                    defline = used_next ? md_ref_line(input, nl, p2, stk, depth) : nx;
                    if (!defline.len) break;
                    next = defline.data - d + defline.len + 1;
                }
                if (p2 != pos) {
                    node_close(e, refs);
                    pos = p2;
                    continue;
                }
            }
        }
    after_ref_defs:;

        if ((f0 == '*' || f0 == '_' || (f0 == '-' && (!paragraph.node || dl->para_interrupt_cm))) &&
            is_hr(d, abs_cs, le)) {
            FLUSH_PARA();
            block_extent(node_create(e, MM_NODE_THEMATIC_BREAK), abs_cs, le);
            pos = adv;
            continue;
        }

        {
            ListMarker lm = list_marker(content, dl);
            if (lm.len && paragraph.node && !dl->para_interrupt_cm && !in_list(stk, depth)) lm.len = 0;
            if (lm.len && !(lm.empty && paragraph.node) && depth + 2 <= CONT_MAX) {
                u8 partial_indent = indent_cm ? 4 : list_partial_indent(rest, rcs, lm.len, rcs_tab);
                FLUSH_PARA();
                MmNode *list = node_create(e, MM_NODE_LIST);
                MmNode *item = list ? node_create(e, MM_NODE_LIST_ITEM) : NULL;
                if (!item) { pos = adv; continue; }
                list->aux = (i16)(lm.ordered ? MM_AUX_ORDERED : 0);
                list->level = lm.delim;
                if (raw_popped) raw_container_break(stk, depth, &raw_popped, (u32)pos);
                list->text_off = (u32)(content.data - d);
                item->text_off = list->text_off;
                if (lm.ordered && dl->list_cm) list->aux |= (i16)(lm.digits << 2);
                stk[depth] = (Container){C_LIST, 0, 0, 0, 0, list};
                depth += 1;
                if (indent_cm) {
                    if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
                    CmListStart start = cm_list_start(line, cursor, (isize)(content.data - line.data), lm);
                    stk[depth++] = (Container){C_ITEM, 0, partial_indent, start.indent, 0, item};
                    cursor = start.content;
                } else {
                    stk[depth++] = (Container){C_ITEM, 0, partial_indent, 0, 0, item};
                }
                if (lm.empty) { pos = adv; continue; }
                rest = indent_cm ? (String){line.data + cursor.off, line.len - cursor.off}
                                 : (String){content.data + lm.len, content.len - lm.len};
                goto item_content;
            }
        }

        goto ordinary_line;

    item_content:
        if (!rest.len || !char_is_alpha(rest.data[0])) goto open_quotes;
        rbase = abs_cs = rest.data - d;
        rcs = rcol = 0;
        rcs_tab = 0;
        content = rest;
        f0 = rest.data[0];
    ordinary_line:
        if (adv < n && (d[adv] == '=' || d[adv] == '-' || d[adv] == ' ' ||
                        d[adv] == '\t' || d[adv] == '>' ||
                        (tables && (d[adv] == '|' || d[adv] == ':'))) &&
            (!paragraph.node || !dl->para_interrupt_cm)) {
            isize le2 = block_line_end(nl, adv, n);
            String l2 = {(u8 *)d + adv, le2 - adv};
            isize off2 = 0;
            int m2 = 0;
            if (depth > 0 && indent_cm) {
                IndentCursor next = {0};
                m2 = match_prefix_cm(stk, depth, l2, &next);
                off2 = next.off;
                memo_cursor = next;
            } else if (depth > 0) {
                m2 = match_prefix(stk, depth, l2, &off2);
            }
            if (depth > 0) { memo_pos = adv; memo_matched = m2; memo_off = off2; }
            if (m2 == depth) {
                IndentCursor lead = depth && indent_cm ? memo_cursor : (IndentCursor){.off = off2};
                isize column = lead.column;
                cm_cursor_indent(&lead, l2.data, l2.len);
                isize col2 = lead.column - column;
                String u2 = {l2.data + lead.off, l2.len - lead.off};
                while (u2.len > 0 && (u2.data[u2.len - 1] == ' ' || u2.data[u2.len - 1] == '\t')) u2.len -= 1;
                int lvl = col2 >= 4 ? 0 : setext_underline(u2);
                if (lvl > 0) {
                    FLUSH_PARA();
                    MmNode *h = node_create(e, MM_NODE_HEADING);
                    if (h) {
                        h->level = (u8)lvl;
                        block_extent(h, abs_cs, le2);
                        isize he = le;
                        while (he > abs_cs && (d[he - 1] == ' ' || d[he - 1] == '\t')) he -= 1;
                        Seg s = {(u32)abs_cs, (u32)(he - abs_cs)};
                        resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
                        node_close(e, h);
                    }
                    pos = le2 < n ? le2 + 1 : n;
                    continue;
                }
                if (!paragraph.node && tables && col2 < 4 && u2.len &&
                    (u2.data[0] == '|' || u2.data[0] == ':' || u2.data[0] == '-') &&
                    pipe_table_fits(content, u2, dl)) {
                    table_header = content;
                    table_rule = u2;
                    table_next = le2 < n ? le2 + 1 : n;
                    goto emit_table;
                }
            }
        }

        if (f0 == '#') {
            int lvl; isize hs, he;
            if (rcol < 4 && atx(content, &lvl, &hs, &he, dl)) {
                FLUSH_PARA();
                MmNode *h = node_create(e, MM_NODE_HEADING);
                if (h) {
                    h->level = (u8)lvl;
                    block_extent(h, abs_cs, le);
                    Seg s = {(u32)(abs_cs + hs), (u32)(he - hs)};
                    resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
                    node_close(e, h);
                }
                pos = adv;
                continue;
            }
        }

    paragraph_line:
        if (!paragraph.node) {
            paragraph.node = node_create(e, MM_NODE_PARAGRAPH);
            if (!paragraph.node) { pos = adv; continue; }
            paragraph.first = paragraph.count;
        }
        paragraph.segments[paragraph.count++] = (Seg){(u32)abs_cs, (u32)(le - abs_cs)};
        pos = adv;

        if (depth == 1 && stk[0].kind == C_QUOTE) {
            for (;;) {
                isize c1 = quote_text_start(d, pos, n);
                if (c1 < 0) break;
                isize le1 = block_line_end(nl, pos, n);
                if (le1 >= n || quote_text_start(d, le1 + 1, n) < 0) break;
                paragraph.segments[paragraph.count++] = (Seg){(u32)c1, (u32)(le1 - c1)};
                BSTAT(quote_hop_lines, 1);
                pos = le1 + 1;
            }
        }

        if (depth == 0) {
            if (stop) {
                isize S = bits_next(stop, le, n);
                BSTAT(hop_tries, 1);
                if (S > le) {
                    BSTAT(hop_hits, 1);
                    BSTAT(hop_lines, bits_count(nl, le, S));
                    paragraph_extend(&paragraph, S);
                    pos = S < n ? S + 1 : n;
                }
            }
            while (pos < n) {
                isize le2 = d[pos] == '\n' ? pos : bits_next(nl, pos, n);
                String l2 = {(u8 *)d + pos, le2 - pos};
                if (!l2.len || is_blank(l2)) {
                    FLUSH_PARA();
                    pos = le2 < n ? le2 + 1 : n;
                    break;
                }
                isize cs = 0;
                b32 lead_tab = 0;
                while (cs < l2.len && (l2.data[cs] == ' ' || l2.data[cs] == '\t')) {
                    lead_tab |= l2.data[cs] == '\t';
                    cs += 1;
                }
                isize s0 = pos + cs;
                String c2 = {(u8 *)d + s0, le2 - s0};
                if (dl->para_interrupt_cm && cs <= 3 && !lead_tab && c2.len &&
                    (c2.data[0] == '=' || c2.data[0] == '-')) {
                    int lvl = setext_underline_cm(c2);
                    if (lvl) {
                        SETEXT_PARA(lvl, le2);
                        pos = le2 < n ? le2 + 1 : n;
                        break;
                    }
                }
                if (tables && cs <= 3 && !lead_tab &&
                    (c2.data[0] == '|' || c2.data[0] == ':' || c2.data[0] == '-')) {
                    table_rule = str_trim_right(c2);
                    table_header = paragraph_table_header(&paragraph, d, table_rule, dl);
                    if (table_header.len) {
                        table_next = le2 < n ? le2 + 1 : n;
                        goto table;
                    }
                }
                if (!dl->para_interrupt_cm) {
                    // As in Markdown.pl, an underline takes only the line above it, and
                    // it and `#` interrupt from the first column. A rule may be indented.
                    u8 f2 = c2.data[0];
                    if (cs == 0 && (f2 == '=' || f2 == '-')) {
                        int lvl = setext_underline_cm(c2);
                        if (lvl) {
                            isize ls = pos - 1;
                            while (d[ls - 1] != '\n') ls -= 1;
                            while ((isize)paragraph.segments[paragraph.count - 1].off >= ls) paragraph.count -= 1;
                            paragraph_extend(&paragraph, ls - 1);
                            FLUSH_PARA();
                            isize hs = ls, he = pos - 1;
                            while (d[hs] == ' ' || d[hs] == '\t') hs += 1;
                            while (d[he - 1] == ' ' || d[he - 1] == '\t') he -= 1;
                            MmNode *h = node_create(e, MM_NODE_HEADING);
                            if (h) {
                                h->level = (u8)lvl;
                                block_extent(h, hs, le2);
                                Seg s = {(u32)hs, (u32)(he - hs)};
                                resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
                                node_close(e, h);
                            }
                            pos = le2 < n ? le2 + 1 : n;
                            break;
                        }
                    }
                    int hl;
                    isize hs = 0, he = 0;
                    if ((cs == 0 && f2 == '#' && atx(c2, &hl, &hs, &he, dl) && hs < he) ||
                        (cs <= 3 && !lead_tab && is_hr(d, s0, le2))) {
                        FLUSH_PARA();
                        break;
                    }
                }
                if (math && cs <= 3 && !lead_tab && starts_math(c2)) break; // decided above
                if (paragraph_interrupts(c2, cs, lead_tab, d, s0, le2, dl, PARA_ROOT)) break;
                if (!dl->indent_cm) {
                    paragraph_extend(&paragraph, le2);
                } else {
                    paragraph.segments[paragraph.count++] = (Seg){(u32)s0, (u32)(le2 - s0)};
                }
                BSTAT(hop_loop_lines, 1);
                if (stop) {
                    isize S = bits_next(stop, le2, n);
                    BSTAT(hop_tries, 1);
                    if (S > le2) {
                        BSTAT(hop_hits, 1);
                        BSTAT(hop_lines, bits_count(nl, le2, S));
                        paragraph_extend(&paragraph, S);
                        le2 = S;
                    }
                }
                pos = le2 < n ? le2 + 1 : n;
            }
        }
        continue;
    table:
        FLUSH_PARA();
    emit_table:
        pos = pipe_table(e, table_header, table_rule, input, table_next,
                         stk, depth, a, scratch, doc_sp, nl, wsnl, dl);
    }
    if (fence.node || (html.node && html.type <= 5)) {
        raw_end = before_line_ending(d, (u32)n);
        if (n && d[n - 1] == '\n' && next_quote(stk, 0, depth) == depth) raw_end = (u32)n;
    }
    if (html.node) {
        close_container_html(e, html.node, html.pending, html.type <= 5 && is_blank(html.pending));
        if (html.type <= 5) html.node->block_end = raw_end;
    }
    FLUSH_PARA();
    cont_pop_to(e, stk, &depth, 0, (u32)pos, raw_end);
    close_indented(e, &indented, pos);
    close_fence(e, &fence, raw_end);
    node_close(e, doc);
#undef FLUSH_PARA
#undef SETEXT_PARA
#undef FINISH_PARA
    return doc;
}

// Normalize line endings for parsing only. Each collapsed CRLF adds one byte to later source offsets.
typedef struct { u64 *crlf; u32 *below; } EolMap;

static String eol_normalize(String input, Arena *a, EolMap *map) {
    isize words = (input.len >> 6) + 1;
    u8 *out = arena_alloc_tail_nozero(a, input.len);
    map->crlf = arena_alloc_tail(a, arena_array_size(words, (isize)sizeof(u64)));
    map->below = arena_alloc_tail_array_nozero(a, words, sizeof(u32));
    if (!out || !map->crlf || !map->below) return (String){0};
    isize w = 0;
    for (isize r = 0; r < input.len;) {
        isize cr = find_any4(input.data, r, input.len, '\r', '\r', '\r', '\r');
        mem_copy(out + w, input.data + r, cr - r);
        w += cr - r;
        if (cr >= input.len) break;
        r = cr + 1;
        if (r < input.len && input.data[r] == '\n') { map->crlf[w >> 6] |= 1ULL << (w & 63); r += 1; }
        out[w++] = '\n';
    }
    u32 count = 0;
    for (isize k = 0; k < words; k += 1) {
        map->below[k] = count;
        count += (u32)__builtin_popcountll(map->crlf[k]);
    }
    return (String){out, w};
}

static inline u32 eol_source(const EolMap *m, u32 o) {
    u64 before = m->crlf[o >> 6] & ((1ULL << (o & 63)) - 1);
    return o + m->below[o >> 6] + (u32)__builtin_popcountll(before);
}

static void eol_remap(MmNode *nodes, isize count, const EolMap *m) {
    for (isize i = 0; i < count; i += 1) {
        MmNode *n = &nodes[i];
        if (mm_has_block_range(n->type)) {
            n->text_off = eol_source(m, n->text_off);
            n->block_end = eol_source(m, n->block_end);
        } else {
            u32 off = eol_source(m, n->text_off);
            n->text_len = eol_source(m, n->text_off + n->text_len) - off;
            n->text_off = off;
        }
    }
}

MmDoc *mm_parse(String input, void *arena_buf, isize arena_size, MmParseMode parse_mode) {
    if (!arena_buf || arena_size <= 0) return NULL;
    // Leave room for bitmap rounding and inline seams in signed 32-bit offsets.
    if (input.len < 0 || input.len > INT32_MAX - 64 || (!input.data && input.len)) return NULL;
    isize scratch_size = arena_size / 4;
    isize main_size = main_arena_cap(arena_size - scratch_size);
    Arena *arena = arena_init(arena_buf, main_size);
    if (!arena) return NULL;
    Arena *scratch = arena_init((char *)arena_buf + main_size, scratch_size);
    if (!scratch) return NULL;
    String source = input;
    EolMap eol = {0};
    u8 *scan_mark = arena->end;
    int math = (parse_mode & MM_PARSE_MATH) != 0;
    NlStop ns = scan_nl_stop(input, arena, math);
    if (ns.has_cr) {
        arena->end = scan_mark;
        input = eol_normalize(source, arena, &eol);
        if (!input.data) return NULL;
        ns = scan_nl_stop(input, arena, math);
    }
    if (!ns.nl) return NULL;

    const ParseRules *rules = parse_mode & MM_PARSE_COMMONMARK ? &g_cm_rules : &g_md_rules;
    ParseRules with_flags;
    u8 escapee[256];
    if (parse_mode & (MM_PARSE_WIKILINK | MM_PARSE_MATH)) {
        with_flags = *rules;
        if (parse_mode & MM_PARSE_WIKILINK) with_flags.inline_mask |= IM_WIKI;
        if (math) {
            with_flags.inline_mask |= IM_MATH;
            if (!rules->escapee['$']) {
                __builtin_memcpy(escapee, rules->escapee, sizeof(escapee));
                escapee['$'] = 1;
                with_flags.escapee = escapee;
            }
        }
        rules = &with_flags;
    }
    b32 tables = !(parse_mode & MM_PARSE_NO_TABLE);

    Emit em = {0};
    em.a = arena;
    em.doc = input.data;
    em.doc_len = input.len;
    MmNode *root = parse_doc(&em, input, ns.breaks + 1, ns.nl, ns.stop, ns.sp, ns.wsnl, arena, scratch, rules, tables);
    if (!root || arena->oom || scratch->oom) return NULL;
    if (input.data != source.data) eol_remap((MmNode *)arena->base, em.n, &eol);
    arena->end = scan_mark;

    // Only nodes occupy the arena head. Reclaim scan storage from the tail before allocating the header.
    MmDoc *doc = arena_alloc_tail(arena, (isize)sizeof(MmDoc));
    if (!doc || arena->oom) return NULL;
    doc->nodes = (MmNode *)arena->base;
    doc->node_count = em.n;
    doc->base = source.data;
    doc->len = source.len;
    doc->arena = arena;
    doc->esc_bits = NULL;
    doc->refs = NULL;
    doc->ref_def_count = em.ref_def_count;
    doc->mode = parse_mode;
    return doc;
}

#include "unicode_classification.inc"
#undef MM_PARSER_HOT
#undef MM_WASM_NOINLINE

#endif // MM_PARSER_C
