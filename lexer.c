// =============================================================================
// Markdown lexer.
//
// One forward pass, processed in CHUNKS. Per chunk we build two bitmaps with
// uniform NEON sweeps — newlines, and the special bytes — then walk the set bits
// of their union in one ctz loop, in position order. Each line is classified on
// the newline that ends the line before it (into a block marker / blank / code-
// or HTML-block mode); between markers, a run of plain bytes becomes one TOK_TEXT
// and each special byte becomes its inline-delimiter token. Lines that cross a
// chunk boundary carry their start across. Lines terminate on '\n' only ('\r'
// stays in the body — no CRLF handling TODO). Chunk size is a parameter, tunable by
// measurement (see test/lexer_bench.c).
//
// Output is a flat Token array that references the input by {off, len}: the
// parser recovers any span’s bytes as input[off .. off+len].
// =============================================================================
#ifndef LEX_C
#define LEX_C

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

enum { LEX_MAX_CHUNK = 1 << 16 }; // bounds the on-stack per-chunk bitmap

#if defined(__aarch64__)
// Nibble mask: 0xF nibble per nonzero byte; ctz(m)>>2 is the byte index. Shared
// with the renderer's escape fast-path (render.c, included after this TU).
static inline u64 neon_nonzero_mask(uint8x16_t v) {
    uint8x16_t t = vtstq_u8(v, v);
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(t), 4)), 0);
}
// 1 bit per byte over a 64-byte block (four lanes); bit j set iff lane byte j is
// nonzero. Same packing as bits_next consumes.
static inline u64 lex_bits64(uint8x16_t v0, uint8x16_t v1, uint8x16_t v2, uint8x16_t v3) {
    static const u8 bitsel[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    uint8x16_t bm = vld1q_u8(bitsel);
    uint8x16_t t0 = vandq_u8(v0, bm), t1 = vandq_u8(v1, bm);
    uint8x16_t t2 = vandq_u8(v2, bm), t3 = vandq_u8(v3, bm);
    uint8x16_t s0 = vpaddq_u8(t0, t1), s1 = vpaddq_u8(t2, t3);
    s0 = vpaddq_u8(s0, s1);
    s0 = vpaddq_u8(s0, s0);
    return vgetq_lane_u64(vreinterpretq_u64_u8(s0), 0);
}
#endif


// =============================================================================
// Inline tokenization. Combines:
//
// -   newline bitmap (line boundaries)
// -   special-character bitmap (17 chars: \, `, *, _, {, }, [, ], (, ), #, +, -, ., !, <, >)
// -   stateful modes (code block, HTML block)
// -   inline-delimiter classification and emission
// =============================================================================

// Token kinds for the flat stream.
typedef enum {
    // The actual content
    TOK_TEXT = 0,

    // Inline delimiters
    TOK_CODE,      // backtick run (length = number of backticks)
    TOK_EMPH,      // single `*` or `_`
    TOK_STRONG,    // double `**` or `__`
    TOK_LINK_OPEN, // `[`
    TOK_LINK_CLOSE,// `]`
    TOK_PAREN_OPEN,// `(`
    TOK_PAREN_CLOSE,// `)`
    TOK_BANG,      // `!` (emitted only when immediately followed by `[`)
    TOK_AUTOLINK,  // `<...>` autolink span (URL or email), covering < .. >
    TOK_HTML_INLINE,// `<tag ...>` / `</tag>` / `<!-- -->` inline span
    TOK_ANGLE_OPEN,// tag-shaped `<` not self-delimited within its line: the
                   // span may close on a later line — parser retries graf-wide
    TOK_CURLY_OPEN, // `{` braces unused for now; we lex them as
    TOK_CURLY_CLOSE,// `}` delimiters for planned brace extensions

    // Block tokens
    TOK_ATX,       // ATX header marker
    TOK_QUOTE,     // blockquote marker `>`
    TOK_BULLET,    // bullet list marker (`-`, `*`, `+`)
    TOK_ORDERED,   // ordered list marker (digits + `.`)
    TOK_ITEM_CONT, // a matched list-item continuation indent (one unit consumed)
    TOK_FENCE,     // code fence (```)
    TOK_HR,        // thematic break (`---`, `***`, `___`)
    TOK_BLANK,     // blank line

    // Mode-specific tokens
    TOK_CODE_BLOCK_LINE, // line content in code block mode (indentation trimmed)
    TOK_HTML_LINE,       // line content in HTML block mode (indentation trimmed)

    TOK__COUNT
} TokenKind;

// Emphasis flanking eligibility, computed at emit time from the
// bytes adjacent to the run — the parser’s delimiter-stack algorithm consumes
// these directly instead of re-reading the input. AT_LINE_START marks the
// first token of each source line (incl. prefix markers): the parser walks
// lines by it — there is no newline token (mirrors lexer.h TOKF_AT_LINE_START).
enum {
    TOKF_CAN_OPEN = 1,
    TOKF_CAN_CLOSE = 2,
    TOKF_AT_LINE_START = 4,

    TOKF_SEAM = 8,          // parser-synthesized: a zero-copy graf’s line seam
    TOKF_WORD_OPEN = 16,    // opener preceded by a word char (intraword start)
    TOKF_WORD_CLOSE = 32
}; // closer followed by a word char (intraword end)

// Token: 16 bytes, power-of-two stride.
typedef struct {
    u32 off;   // byte offset in original input
    u32 len;   // length in bytes
    u8  kind;  // TokenKind
    u8  flags; // TOKF_* (emphasis runs only)
    u8  _pad[2];
    // 4+4+1+1+2 = 12, compiler pads to 16
} Token;

typedef struct {
    Token *tokens;
    isize  count;
    int    oom;    // arena exhausted while emitting
} TokenStream;

// Escapee set (original Markdown, mirrors lexer.c lx_escapable):
// \ ` * _ { } [ ] ( ) # + - . !
// Backslash followed by any of these: skip backslash, include char in text token.
static inline b32 is_escapee(u8 c) {
    switch (c) {
        case '\\': case '`': case '*': case '_': case '{': case '}':
        case '[': case ']': case '(': case ')': case '#': case '+':
        case '-': case '.': case '!':
            return 1;
        default:
            return 0;
    }
}

// ASCII punctuation (mirrors lexer.c lx_punct) — flanking neighbour class.
static inline b32 lex_punct(u8 c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
           (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

// Is byte one of the 17 specials? 256-byte table. This is the SCALAR fallback
// (non-NEON builds, and the <64-byte tail of each chunk); the hot path is the
// nibble-pair NEON classifier in lex_special_bitmap below.
// Specials: \ (0x5C), ` (0x60), * (0x2A), _ (0x5F), { (0x7B), } (0x7D),
//           [ (0x5B), ] (0x5D), ( (0x28), ) (0x29), # (0x23), + (0x2B),
//           - (0x2D), . (0x2E), ! (0x21), < (0x3C), > (0x3E)
static const u8 g_special[256] = {
    ['!'] = 1, ['#'] = 1, ['('] = 1, [')'] = 1, ['*'] = 1, ['+'] = 1,
    ['-'] = 1, ['.'] = 1, ['/'] = 0, ['0'] = 0, ['1'] = 0, ['2'] = 0, ['3'] = 0, ['4'] = 0, ['5'] = 0, ['6'] = 0,
    ['7'] = 0, ['8'] = 0, ['9'] = 0, [':'] = 0, [';'] = 0, ['<'] = 1, ['='] = 0, ['>'] = 1,
    ['?'] = 0, ['@'] = 0, ['A'] = 0, ['B'] = 0, ['C'] = 0, ['D'] = 0, ['E'] = 0, ['F'] = 0,
    ['G'] = 0, ['H'] = 0, ['I'] = 0, ['J'] = 0, ['K'] = 0, ['L'] = 0, ['M'] = 0,
    ['N'] = 0, ['O'] = 0, ['P'] = 0, ['Q'] = 0, ['R'] = 0, ['S'] = 0, ['T'] = 0,
    ['U'] = 0, ['V'] = 0, ['W'] = 0, ['X'] = 0, ['Y'] = 0, ['Z'] = 0, ['['] = 1,
    ['\\'] = 1, [']'] = 1, ['^'] = 0, ['_'] = 1, ['`'] = 1, ['a'] = 0, ['b'] = 0,
    ['c'] = 0, ['d'] = 0, ['e'] = 0, ['f'] = 0, ['g'] = 0, ['h'] = 0, ['i'] = 0,
    ['j'] = 0, ['k'] = 0, ['l'] = 0, ['m'] = 0, ['n'] = 0, ['o'] = 0, ['p'] = 0,
    ['q'] = 0, ['r'] = 0, ['s'] = 0, ['t'] = 0, ['u'] = 0, ['v'] = 0, ['w'] = 0,
    ['x'] = 0, ['y'] = 0, ['z'] = 0, ['{'] = 1, ['|'] = 0, ['}'] = 1, ['~'] = 0
};

static inline b32 is_special(u8 c) {
    return g_special[c];
}

// A '<'-initiated span that is self-delimited within the line (ends before le):
// an autolink (<scheme:...> / <addr@domain>) or inline HTML (<tag ...>, </tag>,
// <tag/>, <!-- ... -->). Returns the byte length of the span (covering '<'..'>'),
// 0 if none. *kind = TOK_AUTOLINK or TOK_HTML_INLINE on success.
static isize lex_angle(const u8 *d, isize i, isize le, u8 *kind) {
    // Autolink first: no whitespace or '<' inside, ends at '>'.
    {
        isize j = i + 1;
        b32 has_at = 0;
        b32 has_colon = 0;
        while (j < le) {
            u8 b = d[j];
            if (b == '>' || b == '<' || b == ' ' || b == '\t') break;
            if (b == '@') has_at = 1;
            if (b == ':') has_colon = 1;
            j += 1;
        }
        if (j < le && d[j] == '>' && j > i + 1) {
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

    // Inline HTML: comment, or a tag whose name begins with a letter.
    if (i + 3 < le && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
        isize e = i + 4;
        while (e + 2 < le && !(d[e] == '-' && d[e + 1] == '-' && d[e + 2] == '>')) e += 1;
        if (e + 2 < le) {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 3 - i;
        }
        return 0;
    }
    isize t = i + 1;
    if (t < le && d[t] == '/') t += 1;
    if (t < le && char_is_alpha(d[t])) {
        t += 1;
        while (t < le && char_is_alnum(d[t])) t += 1;
        isize e = t;
        while (e < le && d[e] != '>' && d[e] != '<') {
            u8 q = d[e];
            if (q == '"' || q == '\'') { // quoted attribute value may hold '>'
                e += 1;
                while (e < le && d[e] != q) e += 1;
                if (e >= le) return 0;
            }
            e += 1;
        }
        if (e < le && d[e] == '>') {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 1 - i;
        }
    }
    return 0;
}

// Leading-whitespace scan from s: returns the byte position past the ws and
// sets *colp to its width in COLUMNS (tab -> next multiple of 4). Space-only
// fast path (columns == bytes); the per-byte column math runs only when a tab
// is actually present in the leading run -- rare, so the hot per-line prologue
// stays the plain byte scan it was before tabs were handled.
static inline isize lex_ws_scan(const u8 *d, isize n, isize s, isize *colp) {
    isize k = s;
    while (k < n && d[k] == ' ') k += 1;
    isize col = k - s;
    if (k < n && d[k] == '\t') {
        while (k < n && (d[k] == ' ' || d[k] == '\t')) {
            col += d[k] == '\t' ? 4 - (col & 3) : 1;
            k += 1;
        }
    }
    *colp = col;
    return k;
}

// One indent unit at d[pos..]: 4 spaces, or 0-3 spaces followed by a tab
// (input is not detabbed; mirrors parser.c's scan_indent_unit). Returns bytes
// consumed, 0 if no full unit is present.
static inline isize lex_indent_unit(const u8 *d, isize pos, isize e) {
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

// Build special-character bitmap for 17 specials.
//
// NEON-accelerated via nibble-pair classification (the simdjson/simdutf
// "structural character" trick), not 17 sequential vceqq_u8/vorrq_u8 pairs:
// profiling found the 17-compare version at 24% of
// lex_n's time on the dense fixture and 60% on prose -- the single largest
// cost in the pass, since it's the only part of the scan that's O(bytes) with
// a large per-byte constant rather than O(lines) or O(specials-found).
//
// The 17 chars split into 5 groups -- {\,_,[,]}, {`}, {*,(,),#,+,-,.,!},
// {{,}}, {<,>} -- such that within each group, every (hi-nibble-of-one,
// lo-nibble-of-another) combination is itself one of the 17 chars (verified
// exhaustively against is_special() over all 256 byte values offline before
// landing this; see git log for the derivation). That
// makes a single 5-bit-per-lane assignment collision-free: bit i set in
// lo_lut[lo(c)] and hi_lut[hi(c)] for every c in group i. Per 16-byte lane:
// split nibbles, two table lookups (vqtbl1q_u8), one vtstq_u8 -- replacing
// 17 compares + 16 ORs with ~5 ops.
static const u8 g_special_lo_lut[16] = {
    0x02, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x04, 0x04, 0x0d, 0x11, 0x0d, 0x14, 0x01,
};
static const u8 g_special_hi_lut[16] = {
    0x00, 0x00, 0x04, 0x10, 0x00, 0x01, 0x02, 0x08,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

// One 64-byte sweep filling BOTH chunk bitmaps (newline + special): the two
// maps read the same cache lines, so fusing them halves the loads — the sweeps
// were separately 25% + 4% of lex self-time on prose (2026-07-02 profile).
static void lex_chunk_bitmaps(const u8 *d, isize len, u64 *nl_map, u64 *sp_map) {
    isize words = (len + 63) >> 6;
    for (isize w = 0; w < words; w += 1) {
        nl_map[w] = 0;
        sp_map[w] = 0;
    }
    isize j = 0;
#if defined(__aarch64__)
    uint8x16_t lo_lut = vld1q_u8(g_special_lo_lut);
    uint8x16_t hi_lut = vld1q_u8(g_special_hi_lut);
    uint8x16_t nib_mask = vdupq_n_u8(0x0F);
    uint8x16_t nl = vdupq_n_u8('\n');

    for (; j + 64 <= len; j += 64) {
        uint8x16_t a0 = vld1q_u8(d + j);
        uint8x16_t a1 = vld1q_u8(d + j + 16);
        uint8x16_t a2 = vld1q_u8(d + j + 32);
        uint8x16_t a3 = vld1q_u8(d + j + 48);

        nl_map[j >> 6] = lex_bits64(
            vceqq_u8(a0, nl), vceqq_u8(a1, nl),
            vceqq_u8(a2, nl), vceqq_u8(a3, nl)
        );

        uint8x16_t lo0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib_mask));
        uint8x16_t lo1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib_mask));
        uint8x16_t lo2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib_mask));
        uint8x16_t lo3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib_mask));

        uint8x16_t hi0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
        uint8x16_t hi1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
        uint8x16_t hi2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
        uint8x16_t hi3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));

        uint8x16_t m0 = vtstq_u8(lo0, hi0);
        uint8x16_t m1 = vtstq_u8(lo1, hi1);
        uint8x16_t m2 = vtstq_u8(lo2, hi2);
        uint8x16_t m3 = vtstq_u8(lo3, hi3);

        sp_map[j >> 6] = lex_bits64(m0, m1, m2, m3);
    }
#endif
    // Scalar fallback for remaining bytes and non-NEON platforms
    for (; j < len; j += 1) {
        if (d[j] == '\n') nl_map[j >> 6] |= 1ULL << (j & 63);
        if (is_special(d[j])) sp_map[j >> 6] |= 1ULL << (j & 63);
    }
}

// Stateful mode tracking
typedef enum {
    MODE_NORMAL = 0,
    MODE_CODE_BLOCK,    // indented or fenced code block
    MODE_HTML_BLOCK     // HTML block
} LexMode;

// Open block containers, tracked across lines so per-line decisions (prefix
// matching, container-relative indented code) are correct. A blockquote wants a
// '>' marker per line; a list item wants one indent unit (4 spaces / tab) of
// continuation, mirroring the block parser's C_QUOTE / C_ITEM.
enum { LEX_CQUOTE, LEX_CITEM };
enum { LEX_CONT_MAX = 64 }; // deeper nesting degrades to inline content

// Context for stateful lexing
typedef struct {
    LexMode mode;
    u8 fence_char;      // for fenced code blocks: the fence character ('`' or '~')
    isize fence_count;  // number of fence characters; 0 = indented code
    u8 cont[LEX_CONT_MAX]; // open container stack (LEX_CQUOTE / LEX_CITEM)
    int cdepth;
    b32 para_open;      // previous line left an open paragraph (lazy continuation)
} LexState;

// Does a line start an HTML block? Markdown.pl's block-level tag set (mirrors
// parser.c is_block_html_tag): only a line opening with one of these tags (or
// its closing form), or '<!' (comment/declaration), starts an HTML block. A
// line led by any other tag (<a>, <b>, <sup>, ...) is a paragraph whose tags
// resolve as inline HTML spans.
static const struct { const char *name; u8 len; } g_lex_block_tags[] = {
    {"p", 1}, {"div", 3}, {"blockquote", 10}, {"pre", 3}, {"table", 5},
    {"dl", 2}, {"ol", 2}, {"ul", 2}, {"address", 7}, {"script", 6},
    {"noscript", 8}, {"form", 4}, {"fieldset", 8}, {"iframe", 6}, {"math", 4},
    {"ins", 3}, {"del", 3}, {"h1", 2}, {"h2", 2}, {"h3", 2}, {"h4", 2},
    {"h5", 2}, {"h6", 2}, {"hr", 2},
};

static inline u8 lex_lower(u8 c) { return (c >= 'A' && c <= 'Z') ? (u8)(c + 32) : c; }

static b32 is_html_block_start(const u8 *d, isize s, isize e) {
    if (s + 1 >= e || d[s] != '<') return 0;
    isize i = s + 1;
    if (d[i] == '!') return 1; // comment / declaration
    if (d[i] == '/') i += 1;      // closing tag
    isize ts = i;
    while (i < e && char_is_alnum(d[i])) i += 1;
    isize len = i - ts;
    if (len == 0 || len > 10) return 0; // longest block tag: "blockquote"
    for (isize t = 0; t < (isize)(sizeof g_lex_block_tags / sizeof *g_lex_block_tags); t += 1) {
        if ((isize)g_lex_block_tags[t].len != len) continue;
        const char *tag = g_lex_block_tags[t].name;
        isize j = 0;
        while (j < len && lex_lower(d[ts + j]) == (u8)tag[j]) j += 1;
        if (j == len) return 1;
    }
    return 0;
}

// Check if a line is a closing fence for the current code block.
static inline b32 is_closing_fence(const u8 *d, isize s, isize e, LexState *st) {
    if (st->fence_char != '`') return 0; // only backtick fences for now
    isize k = s;
    while (k < e && d[k] == ' ') k += 1;
    isize i = k;
    while (i < e && d[i] == '`') i += 1;
    isize run = i - k;
    if (run < st->fence_count) return 0;
    // Closing fence must have at least as many backticks as opening
    // and must be followed by whitespace or end of line
    if (i < e) {
        u8 c = d[i];
        if (c != ' ' && c != '\t' && c != '\n') return 0;
    }
    // Check that the rest of the line is whitespace only
    while (i < e && (d[i] == ' ' || d[i] == '\t')) i += 1;
    return i == e; // closing fence line has only fence + optional trailing whitespace
}

// Find the absolute position of the next '\n' at or after `from`, reusing
// the chunk-wide nl_map bitmap the caller already built via NEON instead of
// re-deriving it with a byte-by-byte scalar scan -- several callers below
// only want this as a boundary (no per-byte inspection needed in between),
// so the bitmap already has the answer sitting in it unused. Falls back to
// a direct scalar scan when `from` isn't covered by nl_map (line started
// before the current chunk) or the newline isn't found within it (line
// extends past the current chunk) -- both rare given chunks are sized in
// KB and lines in bytes, so the fallback only ever scans the rare overflow,
// not re-scanning what the bitmap already covers.
static inline __attribute__((always_inline)) isize lex_find_nl(
    const u8 *d, isize n, isize from, isize c, isize clen, const u64 *nl_map
) {
    if (from >= c && from < c + clen) {
        isize j = from - c;
        isize w = j >> 6;
        isize words = (clen + 63) >> 6;
        u64 m = nl_map[w] & ~((1ULL << (j & 63)) - 1);
        if (m) return c + (w << 6) + __builtin_ctzll(m);
        for (isize w2 = w + 1; w2 < words; w2 += 1) {
            if (nl_map[w2]) return c + (w2 << 6) + __builtin_ctzll(nl_map[w2]);
        }
        from = c + clen; // not found within the bitmap-covered range; scan onward
    }
    while (from < n && d[from] != '\n') from += 1;
    return from;
}

// Bytes that can begin a block marker at line start (ATX '#', quote '>',
// bullet/HR '-','*','+', HR '_', fence '`', HTML '<', ordered-list digits).
// Any other first significant byte, at indent < 4, is an unambiguous paragraph.
static const u8 g_block_starter[256] = {
    ['#'] = 1, ['>'] = 1, ['-'] = 1, ['*'] = 1, ['+'] = 1, ['_'] = 1,
    ['`'] = 1, ['<'] = 1,
    ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1,
    ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
};

// Classify a not-yet-classified line beginning at byte `s` (its line_start),
// emitting the block-marker token -- and, for a code/HTML-block line, its
// content token -- directly into *tokens/*countp. NOT bitmap-driven: markers
// are rare next to inline content, so a bounded scalar lookahead (indent scan +
// first-byte dispatch, scanning to the newline only where validation needs the
// rest of the line: fence info-string, HR run) costs little beside the
// chunk-wide bitmap scan that drives inline content. Returns where the caller
// resumes bitmap-driven scanning: just past a one-token marker; the line end for
// a fully-resolved line (blank, HR, code/HTML-block line), so the caller's next
// text-emission check (pos > text_start) is trivially false and nothing more is
// scanned.
// Match the line at `s` against the open container stack: a blockquote wants a
// '>' marker (emitted as TOK_QUOTE), a list item one indent unit of continuation
// (4 spaces or a tab, consumed silently). Stops at the first container that does
// not continue. Returns how many matched; *pp = content start past the matched
// prefix. Used by both the stateful code/HTML modes and the NORMAL dispatch so
// container-nested code/HTML strip their prefix like everything else.
static inline isize lex_match_prefix(
    Token *tokens, isize *countp, const u8 *d, isize n, isize s, LexState *st, isize *pp
) {
    isize count = *countp, pos = s, matched = 0;
    for (; matched < st->cdepth; matched += 1) {
        if (st->cont[matched] == (u8)LEX_CQUOTE) {
            isize q = pos;
            isize sp = 0;
            while (sp < 3 && q < n && d[q] == ' ') {
                q += 1;
                sp += 1;
            }
            if (q < n && d[q] == '>') {
                tokens[count++] = (Token){(u32)q, 1, (u8)TOK_QUOTE, 0, {0}};
                q += 1;
                sp = 0; // '>' plus up to 3 following spaces (production lx_quote)
                while (sp < 3 && q < n && d[q] == ' ') {
                    q += 1;
                    sp += 1;
                }
                pos = q;
            } else break;
        } else { // LEX_CITEM: one indent unit (4 spaces or a tab)
            isize u = pos;
            isize sp = 0;
            while (sp < 4 && u < n && d[u] == ' ') {
                u += 1;
                sp += 1;
            }
            isize adv = (sp == 4) ? (u - pos) : ((u < n && d[u] == '\t') ? (u + 1 - pos) : -1);
            if (adv < 0) break;
            tokens[count++] = (Token){(u32)pos, (u32)adv, (u8)TOK_ITEM_CONT, 0, {0}};
            pos += adv;
        }
    }
    *countp = count;
    *pp = pos;
    return matched;
}

static inline __attribute__((always_inline)) isize lex_classify_line(
    Token *tokens, isize *countp, const u8 *d, isize n, isize s, LexState *st,
    isize c, isize clen, const u64 *nl_map
) {
    isize count = *countp;
    // Did the previous line leave an open paragraph? Captured before we reset it,
    // for lazy continuation (a line that under-matches the open containers but
    // continues their paragraph) and the paragraph-interrupt rule (indented code
    // cannot start while a paragraph is open). This line sets it fresh below.
    b32 was_para = st->para_open;
    st->para_open = 0;
    // Leading whitespace in COLUMNS (tab -> next multiple of 4), so the
    // indented-code gate (>= 4) is tab-correct. Common case: zero ws bytes.
    isize ind;
    isize k = lex_ws_scan(d, n, s, &ind);

    // Match open container prefixes first (only when any are open), so the
    // stateful code/HTML modes and the NORMAL dispatch all work on the content
    // after the prefix. The common line has none open (cdepth == 0): skip the
    // matcher entirely and keep the top-level k/ind -- the hot path.
    isize pos = s;
    isize matched = 0;
    if (st->cdepth > 0) matched = lex_match_prefix(tokens, &count, d, n, s, st, &pos);

    if (st->mode == MODE_CODE_BLOCK) {
        if (matched == st->cdepth) { // still inside the block's containers
            isize le = lex_find_nl(d, n, pos, c, clen, nl_map);
            if (st->fence_count > 0) {
                if (is_closing_fence(d, pos, le, st)) {
                    st->mode = MODE_NORMAL;
                    st->fence_count = 0;
                    // Emit the closer as a TOK_FENCE: without it the parser
                    // cannot tell "fence closed" from "fence continues" when
                    // the next line is (indented) code again.
                    isize fk = pos; while (fk < le && d[fk] == ' ') fk += 1;
                    isize fr = fk; while (fr < le && d[fr] == '`') fr += 1;
                    tokens[count++] = (Token){(u32)fk, (u32)(fr - fk), (u8)TOK_FENCE, 0, {0}};
                    *countp = count;
                    return le;
                }
                // Fence opens at container-content indent 0, so there is no
                // fence indentation to strip. Blank lines emit a zero-length
                // token so the parser can reconstruct interior blanks.
                tokens[count++] = (Token){(u32)pos, (u32)(le - pos), (u8)TOK_CODE_BLOCK_LINE, 0, {0}};
                *countp = count;
                return le;
            }
            isize ccol; // continuation indent in columns
            isize ck = lex_ws_scan(d, n, pos, &ccol);
            if (ck >= le || d[ck] == '\n') {
                // Whitespace-only line: a BLANK (falls through to NORMAL),
                // not an all-space code line — the parser's blank counter
                // preserves it if the code block resumes.
                st->mode = MODE_NORMAL;
            } else if (ccol >= 4) { // indented code continues: trim one indent unit
                isize j = pos + lex_indent_unit(d, pos, n);
                if (j < le) tokens[count++] = (Token){(u32)j, (u32)(le - j), (u8)TOK_CODE_BLOCK_LINE, 0, {0}};
                *countp = count;
                return le;
            }
            st->mode = MODE_NORMAL; // dedented: reclassify under NORMAL from pos
        } else {
            // Under-matched prefix. A BLANK line closes nothing: the containers
            // stay, and a fence also keeps its mode (interior blank, emitted as
            // a zero-length code line). A non-blank under-match ends the block.
            isize le = lex_find_nl(d, n, pos, c, clen, nl_map);
            isize bk = pos;
            while (bk < le && (d[bk] == ' ' || d[bk] == '\t')) bk += 1;
            if (bk == le) {
                if (st->fence_count > 0) {
                    tokens[count++] = (Token){(u32)pos, 0, (u8)TOK_CODE_BLOCK_LINE, 0, {0}};
                    *countp = count;
                    return le;
                }
                st->mode = MODE_NORMAL; // indented code suspends across the blank
            } else {
                st->mode = MODE_NORMAL; // a container prefix broke: end the code block
                st->cdepth = (int)matched;
            }
        }
    } else if (st->mode == MODE_HTML_BLOCK) {
        if (matched == st->cdepth) {
            isize le = lex_find_nl(d, n, pos, c, clen, nl_map);
            isize ck = pos; while (ck < n && (d[ck] == ' ' || d[ck] == '\t')) ck += 1;
            if (ck == le) { // blank line ends the HTML block
                st->mode = MODE_NORMAL;
                tokens[count++] = (Token){(u32)pos, 0, (u8)TOK_BLANK, 0, {0}};
                *countp = count;
                return le;
            }
            tokens[count++] = (Token){(u32)pos, (u32)(le - pos), (u8)TOK_HTML_LINE, 0, {0}};
            *countp = count;
            return le;
        }
        st->mode = MODE_NORMAL; // blank or prefix break ends the HTML block...
        {
            isize le = lex_find_nl(d, n, pos, c, clen, nl_map);
            isize bk = pos;
            while (bk < le && (d[bk] == ' ' || d[bk] == '\t')) bk += 1;
            if (bk < le) st->cdepth = (int)matched; // ...but a BLANK closes no containers
        }
    }

    // NORMAL. Content begins at pos (container prefixes consumed above). For the
    // common no-container line pos == s, so reuse the top-level k/ind rather than
    // rescanning; otherwise compute the post-prefix indent.
    isize kk, ind2;
    if (pos == s) {
        if (k == n || d[k] == '\n') { // whole line blank: does NOT close containers
            tokens[count++] = (Token){(u32)s, 0, (u8)TOK_BLANK, 0, {0}};
            *countp = count;
            return k;
        }
        kk = k; ind2 = ind;
    } else {
        kk = lex_ws_scan(d, n, pos, &ind2);
        if (kk == n || d[kk] == '\n') { // blank content: does NOT close containers
            tokens[count++] = (Token){(u32)pos, 0, (u8)TOK_BLANK, 0, {0}};
            *countp = count;
            return kk;
        }
    }
    u8 f = d[kk];
    // Lazy paragraph continuation: a non-blank line that stopped matching an open
    // container, but continues its paragraph (previous line was a paragraph and this
    // one does not begin a block marker), stays in the container -- do NOT close it.
    if (matched < st->cdepth && was_para && !g_block_starter[f]) {
        st->para_open = 1;
        *countp = count;
        return pos;
    }
    // Non-blank line: close any open containers it stopped matching. Guarded so the
    // common no-container line (matched == cdepth == 0) pays no store.
    if (matched != st->cdepth) st->cdepth = (int)matched;
    if (ind2 < 4 && !g_block_starter[f]) {
        st->para_open = 1;
        *countp = count;
        return pos;
    } // paragraph

    // Peel any NEW leading container-prefix markers ('>' quote, bullet/ordered
    // list item), pushing each onto st->cont, until the remainder is a leaf block.
    // A line can stack several ("> > x", "> - x", "- > x"). Leaves (ATX, HR, fence,
    // indented code, HTML, paragraph) terminate the loop. A marker that fails its
    // own validation falls out of the switch to the shared ind>=4 / HTML tail.
    goto sp_classify; // iter 1: blank + fast-path already ruled out just above.
    for (;;) {
        kk = lex_ws_scan(d, n, pos, &ind2);
        if (kk == n || d[kk] == '\n') {
            tokens[count++] = (Token){(u32)pos, 0, (u8)TOK_BLANK, 0, {0}};
            *countp = count;
            return kk;
        }
        f = d[kk];
        if (ind2 < 4 && !g_block_starter[f]) {
            st->para_open = 1;
            *countp = count;
            return pos;
        } // paragraph
    sp_classify:
        // Four columns of indentation win over any marker (production order):
        // indented code — or, with an open paragraph, a lazy continuation
        // (indented code cannot interrupt a paragraph).
        if (ind2 >= 4) {
            if (was_para) {
                st->para_open = 1;
                *countp = count;
                return pos;
            }
            isize le = lex_find_nl(d, n, pos, c, clen, nl_map);
            st->mode = MODE_CODE_BLOCK;
            st->fence_count = 0;
            isize j = pos + lex_indent_unit(d, pos, n);
            if (j < le) tokens[count++] = (Token){(u32)j, (u32)(le - j), (u8)TOK_CODE_BLOCK_LINE, 0, {0}};
            *countp = count;
            return le;
        }
        switch (f) {
        case '#': {
            isize i = kk; while (i < n && d[i] == '#') i += 1;
            isize run = i - kk;
            if (run >= 1 && run <= 6 && (i == n || d[i] == '\n' || d[i] == ' ' || d[i] == '\t')) {
                tokens[count++] = (Token){(u32)kk, (u32)run, (u8)TOK_ATX, 0, {0}};
                *countp = count;
                return i;
            }
            break; // not a valid ATX header: fall through to the shared tail
        }
        case '>': {
            tokens[count++] = (Token){(u32)kk, 1, (u8)TOK_QUOTE, 0, {0}};
            if (st->cdepth < LEX_CONT_MAX) st->cont[st->cdepth++] = (u8)LEX_CQUOTE;
            pos = kk + 1;
            { // '>' plus up to 3 following spaces (production lx_quote); more
              // indentation stays with the content (indented code in a quote)
                isize sp = 0;
                while (sp < 3 && pos < n && d[pos] == ' ') { pos += 1; sp += 1; }
            }
            continue; // peel the next prefix marker
        }
        case '-': case '*': case '+': {
            if (f != '+') { // HR wins over bullet (production order): "* * *" is a break
                isize i = kk, cnt = 0;
                while (i < n && d[i] != '\n') {
                    if (d[i] == f) {
                        cnt += 1;
                    } else if (d[i] != ' ' && d[i] != '\t') {
                        cnt = -1;
                        break;
                    }
                    i += 1;
                }
                if (cnt >= 3) {
                    tokens[count++] = (Token){(u32)kk, (u32)(i - kk), (u8)TOK_HR, 0, {0}};
                    *countp = count;
                    return i;
                }
            }
            if (kk + 1 < n && (d[kk + 1] == ' ' || d[kk + 1] == '\t')) {
                tokens[count++] = (Token){(u32)kk, 1, (u8)TOK_BULLET, 0, {0}};
                if (st->cdepth < LEX_CONT_MAX) st->cont[st->cdepth++] = (u8)LEX_CITEM;
                pos = kk + 2;
                continue; // list item is a container: peel its content's prefix too
            }
            break;
        }
        case '_': {
            isize i = kk;
            isize cnt = 0;
            while (i < n && d[i] != '\n') {
                if (d[i] == '_') cnt++;
                else if (d[i] != ' ' && d[i] != '\t') { cnt = -1; break; }
                i += 1;
            }
            if (cnt >= 3) {
                tokens[count++] = (Token){(u32)kk, (u32)(i - kk), (u8)TOK_HR, 0, {0}};
                *countp = count;
                return i;
            }
            break;
        }
        case '`': {
            // A fence opens only at indent 0 relative to the container content
            // (production lx_fence_open runs post-prefix with no space skip);
            // an indented backtick run is inline content of a paragraph.
            isize i = kk;
            while (i < n && d[i] == '`') i += 1;
            isize run = i - kk;
            if (run >= 3 && ind2 == 0) {
                isize le = i;
                b32 valid = 1;
                while (le < n && d[le] != '\n') { if (d[le] == '`') valid = 0; le += 1; }
                if (valid) {
                    st->mode = MODE_CODE_BLOCK;
                    st->fence_char = '`';
                    st->fence_count = run;
                    tokens[count++] = (Token){(u32)kk, (u32)run, (u8)TOK_FENCE, 0, {0}};
                    if (le > i) tokens[count++] = (Token){(u32)i, (u32)(le - i), (u8)TOK_CODE_BLOCK_LINE, 0, {0}};
                    *countp = count;
                    return le;
                }
            }
            break;
        }
        default:
            if (char_is_digit(f)) {
                isize i = kk; while (i < n && char_is_digit(d[i])) i += 1;
                if (i < n && d[i] == '.' && i + 1 < n && (d[i + 1] == ' ' || d[i + 1] == '\t')) {
                    tokens[count++] = (Token){(u32)kk, (u32)(i - kk + 1), (u8)TOK_ORDERED, 0, {0}};
                    if (st->cdepth < LEX_CONT_MAX) st->cont[st->cdepth++] = (u8)LEX_CITEM;
                    pos = i + 2;
                    continue; // list item is a container: peel its content's prefix too
                }
            }
            break;
        }

        // Leaf tail (indent < 4 — indented code was handled before the switch).
        // HTML block: top level only (no open containers), block-tag whitelist.
        // Inside containers, or for inline-level tags, the line is a paragraph
        // and its tags resolve as TOK_HTML_INLINE spans in the inline scan.
        if (f == '<' && st->cdepth == 0 && is_html_block_start(d, kk, n)) {
            st->mode = MODE_HTML_BLOCK;
            isize le = lex_find_nl(d, n, kk + 1, c, clen, nl_map);
            tokens[count++] = (Token){(u32)kk, (u32)(le - kk), (u8)TOK_HTML_LINE, 0, {0}};
            *countp = count;
            return le;
        }
        // Paragraph: nothing more consumed, remainder available for inline scan.
        st->para_open = 1;
        *countp = count;
        return pos;
    }
}

// The single-pass lexer: a chunked scan producing the flat token stream.
//
// Per chunk: two NEON sweeps (newline bitmap, special-char bitmap), then ONE
// ctz loop walks every set bit of their union in position order. Each line is
// classified (lex_classify_line, above) the moment the newline that ends the
// line before it is popped; the marker/mode-line it emits advances `text_start`
// past whatever it consumed, and those bits are masked out of the word so they
// are never iterated. A straggler bit with pos < text_start (a multi-char
// delimiter run's interior, or an escaped char's own special-bit) is skipped
// rather than redispatched. Keeping both sweeps chunk-wide is what makes short
// lines (the common case) cheap: no from-scratch per-line bitmap rebuild, the
// way the per-line approach this replaced did.
static TokenStream lex_n(String input, Arena *a, isize chunk) {
    TokenStream ts = {0};
    if (chunk < 64) chunk = 64;
    if (chunk > LEX_MAX_CHUNK) chunk = LEX_MAX_CHUNK;
    chunk &= ~(isize)63;

    isize n = input.len;
    // Worst case: one token per input byte — every emitted token consumes at
    // least one byte of its line (a line's newline byte covers its one possible
    // zero-length BLANK/code-line token); only a trailing newline-less line can
    // exceed that by one. Small slack on top.
    isize cap = n + 16;
    Token *tokens = arena_alloc_nozero(a, cap * (isize)sizeof(Token));
    if (!tokens) {
        ts.oom = 1;
        return ts;
    }

    const u8 *d = input.data;
    u64 nl_map[LEX_MAX_CHUNK / 64];
    u64 sp_map[LEX_MAX_CHUNK / 64];

    isize count = 0;
    isize line_start = 0;
    isize text_start = 0;
    // Bits below inert_until are skipped WITHOUT ending the pending text run:
    // an escaped char's own special-bit, or the interior of a delimiter run
    // that turned out inert (no flanking side) and so stays in the text.
    isize inert_until = 0;
    // Index of the current line's first token, stamped with TOKF_AT_LINE_START
    // when the next line begins (deferred: a line may emit nothing — closing
    // fence, lazy prefix — in which case the index carries to the next line).
    isize line_first = 0;
    b32 line0_done = 0;  // line 0 has no preceding newline: classify it up front
    LexState st = {MODE_NORMAL, 0, 0, {0}, 0, 0};

    for (isize c = 0; c < n; c += chunk) {
        isize clen = n - c < chunk ? n - c : chunk;
        lex_chunk_bitmaps(d + c, clen, nl_map, sp_map);
        isize words = (clen + 63) >> 6;

        // Classification is triggered eagerly at each newline (the next line's
        // start is known the moment we pop the newline that ends the current
        // one), so there is no per-bit "need_classify" check in the hot loop.
        // Line 0 is the only line with no preceding newline -- classify it here.
        if (!line0_done) {
            text_start = lex_classify_line(tokens, &count, d, n, line_start, &st, c, clen, nl_map);
            line0_done = 1;
        }

        for (isize w = 0; w < words; w += 1) {
            u64 nlw = nl_map[w];
            isize base = c + (w << 6);
            u64 m = nlw | sp_map[w];
            // Drop bits a marker / mode-line already consumed (text_start past
            // this word's start): they are never re-dispatched, so masking them
            // out of the word avoids iterating them at all (vs. pop-then-skip).
            if (text_start > base) {
                isize off = text_start - base;
                if (off >= 64) continue; // whole word consumed
                m &= ~((1ULL << off) - 1);
            }
            while (m) {
                isize local = __builtin_ctzll(m);
                isize p = base + local;
                m &= m - 1;

                if (p < text_start) continue;  // interior of an emitted multi-char token
                if (p < inert_until) continue; // interior of an inert run / escaped char

                if (((nlw >> local) & 1u) != 0) {
                    if (p > text_start) {
                        tokens[count++] = (Token){(u32)text_start, (u32)(p - text_start), (u8)TOK_TEXT, 0, {0}};
                    }
                    line_start = p + 1;
                    if (count > line_first) {
                        tokens[line_first].flags |= (u8)TOKF_AT_LINE_START;
                        line_first = count;
                    }
                    if (line_start < n) {
                        text_start = lex_classify_line(tokens, &count, d, n, line_start, &st, c, clen, nl_map);
                        // Same masking as at the top of the word loop, applied
                        // to the line just classified within the current word.
                        if (text_start > base) {
                            isize off = text_start - base;
                            if (off >= 64) {
                                m = 0; // rest of the word is consumed
                            } else {
                                m &= ~((1ULL << off) - 1);
                            }
                        }
                    } else {
                        text_start = line_start; // trailing newline: nothing after it
                    }
                    continue;
                }

                // Delimiter dispatch. FLUSH ends the pending text run before an
                // emitted token; inert bytes fall through with no flush and no
                // token, staying inside the run (production leaves them in text).
#define LEX_FLUSH() do { if (p > text_start) \
    tokens[count++] = (Token){(u32)text_start, (u32)(p - text_start), (u8)TOK_TEXT, 0, {0}}; } while (0)
                u8 ch = d[p];
                switch (ch) {
                case '\\':
                    if (p + 1 < n && is_escapee(d[p + 1])) {
                        LEX_FLUSH();
                        text_start = p + 1;  // skip backslash; escaped char starts the next run
                        inert_until = p + 2; // ...and isn't re-dispatched as a delimiter
                    }
                    // lone backslash (no escapee follows): stays in the pending run
                    break;
                case '`': {
                    isize j = p + 1;
                    while (j < n && d[j] == '`') j += 1;
                    LEX_FLUSH();
                    tokens[count++] = (Token){(u32)p, (u32)(j - p), (u8)TOK_CODE, 0, {0}};
                    text_start = j;
                    break;
                }
                case '*': case '_': {
                    isize j = p + 1;
                    while (j < n && d[j] == ch) j += 1;
                    // Flanking, relaxed from CommonMark to allow intraword
                    // emphasis for every delimiter char: a run opens if a
                    // non-space follows, closes if a non-space precedes. The
                    // whitespace guards stay (space after => can't open, space
                    // before => can't close); dropped is CommonMark's word-
                    // boundary/punctuation test, which kept foo*bar*baz and
                    // foo_bar_baz literal. A run with neither side is inert.
                    // TOKF_WORD_OPEN / TOKF_WORD_CLOSE mark a run whose left /
                    // right neighbour is a word char (not space/punct/start):
                    // emphasis that would begin / end mid-word. The resolver
                    // only lets such a run pair within the same word, so
                    // emphasis can neither start nor end mid-word across a space
                    // (foo*bar baz* and *blah bl*ah both stay literal); a
                    // punctuation-flanked run like (*foo bar*) is not
                    // word-internal on either side and spans freely.
                    // TODO: consider CommonMark's asymmetric rule that blocks
                    // intraword '_' (so snake_case identifiers written in prose
                    // stay literal) while keeping '*' intraword. Deferred
                    // 2026-07-03 pending real-world false positives.
                    u8 prev = p > 0 ? d[p - 1] : 0;
                    u8 next = j < n ? d[j] : 0;
                    b32 can_open = next != 0 && !char_is_space(next);
                    b32 can_close = prev != 0 && !char_is_space(prev);
                    b32 word_open = (
                        can_open && prev != 0 && !char_is_space(prev) && !lex_punct(prev)
                    );
                    b32 word_close = (
                        can_close && next != 0 && !char_is_space(next) && !lex_punct(next)
                    );
                    if (can_open || can_close) {
                        LEX_FLUSH();
                        u8 fl = (u8)(
                            (can_open ? TOKF_CAN_OPEN : 0) | (can_close ? TOKF_CAN_CLOSE : 0) |
                            (word_open ? TOKF_WORD_OPEN : 0) | (word_close ? TOKF_WORD_CLOSE : 0)
                        );
                        u8 kind = ((j - p) % 2 == 0) ? (u8)TOK_STRONG : (u8)TOK_EMPH;
                        tokens[count++] = (Token){(u32)p, (u32)(j - p), kind, fl, {0}};
                        text_start = j;
                    } else {
                        inert_until = j; // run stays in the pending text
                    }
                    break;
                }
                case '!':
                    if (p + 1 < n && d[p + 1] == '[') {
                        LEX_FLUSH();
                        tokens[count++] = (Token){(u32)p, 1, (u8)TOK_BANG, 0, {0}};
                        text_start = p + 1; // next popped bit emits the '['
                    }
                    break; // lone '!' is text
                case '<': {
                    isize le = lex_find_nl(d, n, p, c, clen, nl_map);
                    u8 akind = 0;
                    isize alen = lex_angle(d, p, le, &akind);
                    if (alen) {
                        LEX_FLUSH();
                        tokens[count++] = (Token){(u32)p, (u32)alen, akind, 0, {0}};
                        text_start = p + alen;
                    } else if (p + 1 < n && d[p + 1] != ' ' && d[p + 1] != '\t' && d[p + 1] != '\n') {
                        // Tag-shaped but not closed within the line: the span
                        // may end on a later line of the same graf — emit the
                        // '<' so the parser can retry the scan graf-wide. A
                        // literal-looking '<' (whitespace follows) stays text.
                        LEX_FLUSH();
                        tokens[count++] = (Token){(u32)p, 1, (u8)TOK_ANGLE_OPEN, 0, {0}};
                        text_start = p + 1;
                    }
                    break;
                }
                case '[': case ']': case '(': case ')': case '{': case '}': {
                    static const u8 one[128] = {
                        ['['] = TOK_LINK_OPEN,  [']'] = TOK_LINK_CLOSE,
                        ['('] = TOK_PAREN_OPEN, [')'] = TOK_PAREN_CLOSE,
                        ['{'] = TOK_CURLY_OPEN, ['}'] = TOK_CURLY_CLOSE,
                    };
                    LEX_FLUSH();
                    tokens[count++] = (Token){(u32)p, 1, one[ch], 0, {0}};
                    text_start = p + 1;
                    break;
                }
                default:
                    break; // '.', '-', '+', '#', '>': no inline meaning, stays in text
                }
#undef LEX_FLUSH
            }
        }
    }
    // Trailing line with no closing '\n'. It was already classified when the
    // preceding newline was popped (or by the line-0 path); only its text tail
    // remains to be emitted.
    if (text_start < n) {
        tokens[count++] = (Token){(u32)text_start, (u32)(n - text_start), (u8)TOK_TEXT, 0, {0}};
    }
    if (count > line_first) tokens[line_first].flags |= (u8)TOKF_AT_LINE_START;

    ts.tokens = tokens;
    ts.count = count;
    return ts;
}

static TokenStream lex(String input, Arena *a) { return lex_n(input, a, 4096); }

#endif // LEX_C
