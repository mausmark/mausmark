// ============================================================================
// Markdown parser — single-owner, line-driven block pass over a stateless SIMD
// scan substrate, with zero-copy per-leaf inline tokenization. One pass owns
// block structure (no separate block token stream); inline runs per leaf.
//
// Amalgamation unit: #included into a platform root (mausmark.c / test.c /
// bench.c) after base.h + parser.h + document.c, forming one TU per binary.
// formatter.c and render.c follow this; generic SIMD/bit helpers they share (neon_nonzero_mask,
// bits64) live in base.h.
// ============================================================================
#ifndef MM_PARSER_C
#define MM_PARSER_C

// ----------------------------------------------------------------------------
// Scan + inline helpers: token types, char classes, the special-byte table,
// the autolink/inline-HTML span scanner, ws/indent scans, and the
// HTML-block-start classifier. Shared by the inline resolver and the block
// pass below.
// ----------------------------------------------------------------------------

typedef enum {
    // Tokens are delimiters only. Text is whatever lies between them, so a
    // token that stays literal needs no handling at all. The two kinds below
    // mark the only bytes that are *not* text.
    TOK_SEAM = 0,  // line seam of a zero-copy run: off is the '\n', len reaches
                   // the next segment's first byte; bytes past the '\n' are the
                   // stripped container prefix
    TOK_ESCAPE,    // a backslash that escapes the next byte and is dropped

    // Inline delimiters
    TOK_CODE,      // backtick run (length = number of backticks)
    TOK_EMPH,      // single `*` or `_`
    TOK_STRONG,    // double `**` or `__`
    TOK_LINK_OPEN, // `[`
    TOK_LINK_CLOSE,// `]`
    TOK_PAREN_CLOSE,// `)` after a `[` in the same scan; `(` is never a token
    TOK_BANG,      // `!` (emitted only when immediately followed by `[`)
    TOK_AUTOLINK,  // `<...>` autolink span (URL or email), covering < .. >
    TOK_HTML_INLINE,// `<tag ...>` / `</tag>` / `<!-- -->` inline span
    TOK_ANGLE_OPEN,// tag-shaped `<` not self-delimited within its line: the
                   // span may close on a later line — parser retries inline run-wide
    TOK_CURLY_OPEN, // `{` a matched pair becomes a rich MM_NODE_BRACE_SPAN
    TOK_CURLY_CLOSE,// `}` its own slice excludes these delimiters
    TOK_BREAK,      // a bare `\` at a line ending: CommonMark's second hard-break
                    // spelling. A token rather than a byte scan in emit_text_run
                    // because only the tokenizer knows the escape structure --
                    // `foo\\\` has three backslashes, the pair collapses, and the
                    // third is the break, which parity over a text run whose
                    // start is itself mid-escape cannot see

    TOK_RAW_AMP,    // escaped '&' in CommonMark text: not an entity introducer

    TOK__COUNT
} TokenKind;
// Emphasis flanking eligibility, computed at emit time from the
// bytes adjacent to the run — the parser’s delimiter-stack algorithm consumes
// these directly instead of re-reading the input.
enum {
    TOKF_CAN_OPEN = 1,
    TOKF_CAN_CLOSE = 2,
    // On link-open tokens, an earlier inner-link probe skipped over this token
    // inside code or an angle span. Such an opener cannot reuse that probe.
    TOKF_PROBE_SKIPPED = 4,

    TOKF_SEAM = 8,          // set on every TOK_SEAM, for scans that test flags
    TOKF_WORD_OPEN = 16,    // opener preceded by a word char (intraword start)
    TOKF_WORD_CLOSE = 32,   // closer followed by a word char (intraword end)

    // A backtick run that a backslash escaped. It may CLOSE a code span but not
    // open one, which is the asymmetry both references describe: Markdown's way
    // to put a literal backtick in a span is to double the delimiter, never to
    // escape it, so once a span is open the escape has no meaning and the
    // backslash is content. `\`not code`` stays literal (the escape applies)
    // while ``foo\`bar`` closes at the escaped tick, content "foo\".
    TOKF_ESCAPED = 64
};

// Token: 16 bytes, power-of-two stride.
typedef struct {
    u32 off;   // byte offset in original input
    u32 len;   // length in bytes
    u8  kind;  // TokenKind
    u8  flags; // TOKF_* (emphasis runs only)
    u8  _pad[2];
    // TOK_CURLY_OPEN: the distance in tokens to the next '}' token of any
    // nesting, or TM_NONE when the array holds none (see curly_close_ahead).
    //
    // TOK_LINK_OPEN: what an earlier bracket scan learned about this one,
    // so no later scan repeats it. 0 is unknown. Otherwise the distance in
    // tokens to its closing bracket, or with TM_NONE set, the distance to the
    // token where a scan stopped without finding one. While a scan is running
    // it holds the distance back to the enclosing open bracket instead.
    u32 match;
} Token;
#define TM_NONE 0x80000000u

// Inline construct mask: which delimiter classes the tokenizer may emit in a
// given context. A cleared bit means those bytes stay literal text. Top-level
// content enables everything (IM_ALL); nested contexts drop bits (e.g. link
// text clears IM_LINK — a link cannot contain another link, so '[' is a plain
// char there, saving the wasted link-parse attempt).
enum {
    IM_EMPH  = 1,   // * _  emphasis / strong
    IM_CODE  = 2,   // `    code spans
    IM_LINK  = 4,   // [ ] ! ( )  links / images
    IM_ANGLE = 8,   // <    autolink / inline HTML
    IM_CURLY = 16,  // { }  custom spans
    IM_ALL   = IM_EMPH | IM_CODE | IM_LINK | IM_ANGLE | IM_CURLY,
};

// Escapee sets, one per dialect. Backslash followed by a member: skip the
// backslash, include the character in the text token.
//
// A table rather than a switch because this is the one dialect difference that
// sits in the byte loop -- `d->escapee[c]` costs the same load either way, while
// a mode test here would be a branch per backslash. The two are selected by the
// ParseRules table below.
//
// Original Markdown's set, which is what Markdown.pl escapes:
//     \ ` * _ { } [ ] ( ) # + - . !
static const u8 g_escapee_md[256] = {
    ['\\'] = 1, ['`'] = 1, ['*'] = 1, ['_'] = 1, ['{'] = 1, ['}'] = 1,
    ['['] = 1, [']'] = 1, ['('] = 1, [')'] = 1, ['#'] = 1, ['+'] = 1,
    ['-'] = 1, ['.'] = 1, ['!'] = 1,
};

// CommonMark escapes every ASCII punctuation character. The difference from the
// set above is 17 more: " $ % & ' , / : ; < = > ? @ ^ | ~
static const u8 g_escapee_cm[256] = {
    ['!'] = 1, ['"'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1, ['\''] = 1,
    ['('] = 1, [')'] = 1, ['*'] = 1, ['+'] = 1, [','] = 1, ['-'] = 1, ['.'] = 1,
    ['/'] = 1, [':'] = 1, [';'] = 1, ['<'] = 1, ['='] = 1, ['>'] = 1, ['?'] = 1,
    ['@'] = 1, ['['] = 1, ['\\'] = 1, [']'] = 1, ['^'] = 1, ['_'] = 1, ['`'] = 1,
    ['{'] = 1, ['|'] = 1, ['}'] = 1, ['~'] = 1,
};

#if defined(__aarch64__) && !defined(__wasm__)
// Emphasis neighbour bits: Markdown space, CommonMark space, punctuation, word.
static inline u8 emphasis_ascii_class(u8 c) {
    // NUL/tab..CR/space; CommonMark excludes vertical tab. Mask every shift.
    u64 low = 0x0000000100003e01ULL;
    b32 mdsp = c < 64 && ((low >> (c & 63)) & 1);
    b32 cmsp = c < 64 && (((low & ~(1ULL << 11)) >> (c & 63)) & 1);
    // ASCII punctuation in the low and high 64-byte halves.
    u64 p0 = 0xfc00fffe00000000ULL, p1 = 0x78000001f8000001ULL;
    b32 punct = c < 128 && (((c < 64 ? p0 : p1) >> (c & 63)) & 1);
    return (u8)(mdsp | (cmsp << 1) | (punct << 2) |
                ((c != 0 && c < 128 && !mdsp && !punct) << 3));
}
#endif

// ASCII punctuation — flanking neighbour class.
static inline b32 is_ascii_punct(u8 c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
           (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

// Definitions live after the parser so the large, cold Unicode range predicate
// does not displace the block/inline hot path in the unity build.
static inline b32 cm_flank_space(u32 uc);
static inline b32 cm_flank_punct(u32 uc);

// Parser-only UTF-8 step for emphasis neighbors and oversized chunk boundaries.
// The renderer keeps its own
// byte-preserving decoder for reference labels; malformed input here is a
// replacement character, never a spurious Latin-1 punctuation mark.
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

// Only reached for a non-ASCII neighbor of a CommonMark emphasis run. Invalid
// UTF-8 is treated as U+FFFD (neither whitespace nor punctuation), rather than
// interpreting the malformed lead byte as a Latin-1 punctuation character.
static u32 cm_flank_after(String s, isize pos) {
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

// Word char for the intraword emphasis rule: an ASCII byte that is neither
// whitespace nor punctuation. Non-ASCII bytes (>= 0x80) are boundaries, so
// Unicode punctuation such as em/en-dashes and curly quotes doesn't glue
// emphasis delimiters into a "word" (their trailing UTF-8 bytes would slip
// past is_ascii_punct otherwise). Non-ASCII letters count as boundaries too.
static inline b32 is_word_char(u8 c) {
    return c != 0 && c < 0x80 && !char_is_space(c) && !is_ascii_punct(c);
}

// Canonical inline-special set (12 bytes): the only bytes the inline tokenizer
// stops on. This 256-byte table is the SCALAR fallback (non-NEON builds and the
// <64-byte tail of each chunk); the hot path is the nibble-pair NEON classifier
// (g_lo_lut/g_hi_lut) in scan_nl_stop / leaf_sp. The two encodings must agree —
// test.c's special_set_consistency asserts they do over all 256 bytes.
// Specials: ! (0x21), ( (0x28), ) (0x29), * (0x2A), < (0x3C), [ (0x5B),
//           \ (0x5C), ] (0x5D), _ (0x5F), ` (0x60), { (0x7B), } (0x7D).
// (Block markers #, +, -, ., > carry no inline meaning and are NOT here: the
// block pass reads content bytes directly and never consults this set.)
static const u8 g_special[256] = {
    ['!'] = 1, ['('] = 1, [')'] = 1, ['*'] = 1, ['<'] = 1, ['['] = 1,
    ['\\'] = 1, [']'] = 1, ['_'] = 1, ['`'] = 1, ['{'] = 1, ['}'] = 1,
};

static inline b32 is_special(u8 c) {
    return g_special[c];
}

// Forward decl: SIMD helper lives with the rest of the scan section below,
// but scan_angle here (and the link-def parsing further down) want it too.

// -----------------------------------------------------------------------------
// The CommonMark 0.31.2 `<...>` grammar (spec 6.5 Autolinks, 6.6 Raw HTML).
//
// This is a delimiter rule, not HTML validation. The grammar is what tells the
// parser where a raw-HTML span *ends* and whether one starts at all, exactly as
// the flanking rules decide whether a `*` run opens emphasis. Nothing inside an
// accepted span is inspected, decoded or repaired -- mausmark is still not
// HTML-aware, and a rejected span is
// left as the literal text the author wrote.
//
// The Markdown dialect keeps scan_angle_loose below, which accepts any
// `<`..`>` whose first byte after the angle is a letter. That is a deliberate
// split, not an oversight: original Markdown has no tag grammar of its own.
//
// Byte classes, spelled as predicates rather than one combined table -- this is
// reached only on a '<', so legibility wins over a load.
// -----------------------------------------------------------------------------
static inline b32 cm_tag_char(u8 c) { return char_is_alnum(c) || c == '-'; }
static inline b32 cm_attr_start(u8 c) { return char_is_alpha(c) || c == '_' || c == ':'; }
static inline b32 cm_attr_char(u8 c) {
    return char_is_alnum(c) || c == '_' || c == '.' || c == ':' || c == '-';
}
static inline b32 cm_scheme_char(u8 c) {
    return char_is_alnum(c) || c == '+' || c == '.' || c == '-';
}

// An email autolink's local part: alnum plus  - . ! # $ % & ' * + / = ? ^ _ ` { | } ~
static inline b32 cm_local_char(u8 c) {
    static const u8 ok[256] = {
        ['-'] = 1, ['.'] = 1, ['!'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1,
        ['\''] = 1, ['*'] = 1, ['+'] = 1, ['/'] = 1, ['='] = 1, ['?'] = 1, ['^'] = 1,
        ['_'] = 1, ['`'] = 1, ['{'] = 1, ['|'] = 1, ['}'] = 1, ['~'] = 1,
    };
    return char_is_alnum(c) || ok[c];
}

// Tag whitespace. A newline is included because a tag may span a soft-wrap seam;
// CommonMark also forbids a blank line inside one, which needs no check here --
// scan_angle is only ever handed a range inside a single paragraph.
static inline b32 cm_tag_ws(u8 c) { return c == ' ' || c == '\t' || c == '\n'; }

// A domain: dot-separated labels of 1-63 alnum bytes, '-' allowed only in the
// interior of a label.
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

// Returns the span length, 0 if the grammar rejects it, or -1 if the scan hit
// `le` mid-construct. The caller distinguishes those two: only -1 is worth a
// inline run-wide retry, and that retry costs the whole paragraph its zero-copy path
// (inline_zero_copy_ok), so a definite reject must not ask for one.
static isize scan_angle_cm(const u8 *d, isize i, isize le, u8 *kind) {
    // --- Autolinks. Both forms end at the first '>' with no space or '<' before
    // it, so one bounded scan finds the candidate for either.
    {
        isize j = find_any4(d, i + 1, le, '>', '<', ' ', '\t');
        if (j < le && d[j] == '>' && j > i + 1) {
            const u8 *s = d + i + 1;
            isize n = j - (i + 1);
            // URI: a 2-32 byte scheme, ':', then anything but an ASCII control
            // (space and '<' are already excluded by the scan above).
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
            // Email: local@domain.
            isize at = 0;
            while (at < n && cm_local_char(s[at])) at += 1;
            if (at > 0 && at < n && s[at] == '@' && cm_domain_ok(s + at + 1, n - at - 1)) {
                *kind = (u8)TOK_AUTOLINK;
                return j + 1 - i;
            }
        }
    }

    // --- Raw HTML. Comment, processing instruction, CDATA, declaration, tag.
    if (i + 1 < le && d[i + 1] == '!') {
        if (i + 3 < le && d[i + 2] == '-' && d[i + 3] == '-') {
            // `<!-->` and `<!--->` are complete comments; otherwise `<!--`..`-->`
            // with no further condition on the interior (0.31.2 dropped them).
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
            while (e + 2 < le) {
                e = find_any4(d, e, le - 2, '-', '-', '-', '-');
                if (e >= le - 2) break;
                if (d[e + 1] == '-' && d[e + 2] == '>') {
                    *kind = (u8)TOK_HTML_INLINE;
                    return e + 3 - i;
                }
                e += 1;
            }
            return -1;
        }
        if (i + 8 < le && d[i + 2] == '[' && d[i + 3] == 'C' && d[i + 4] == 'D' &&
            d[i + 5] == 'A' && d[i + 6] == 'T' && d[i + 7] == 'A' && d[i + 8] == '[') {
            isize e = i + 9;
            while (e + 2 < le) {
                e = find_any4(d, e, le - 2, ']', ']', ']', ']');
                if (e >= le - 2) break;
                if (d[e + 1] == ']' && d[e + 2] == '>') {
                    *kind = (u8)TOK_HTML_INLINE;
                    return e + 3 - i;
                }
                e += 1;
            }
            return -1;
        }
        // Declaration: `<!`, an ASCII letter, then anything up to the first '>'.
        if (i + 2 >= le) return -1;
        if (!char_is_alpha(d[i + 2])) return 0;
        isize e = find_any4(d, i + 3, le, '>', '>', '>', '>');
        if (e >= le) return -1;
        *kind = (u8)TOK_HTML_INLINE;
        return e + 1 - i;
    }
    if (i + 1 < le && d[i + 1] == '?') {
        isize e = i + 2;
        while (e + 1 < le) {
            e = find_any4(d, e, le - 1, '?', '?', '?', '?');
            if (e >= le - 1) break;
            if (d[e + 1] == '>') {
                *kind = (u8)TOK_HTML_INLINE;
                return e + 2 - i;
            }
            e += 1;
        }
        return -1;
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
    // Open tag: attributes, then optional whitespace, an optional '/', and '>'.
    // Each attribute needs leading whitespace, which is what rejects the shapes
    // that dominate a docs corpus -- `<curl/curl.h>`, `<string.h>`, `<opt=val>`.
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
            if (t == v) return 0;   // an unquoted value may not be empty
        }
    }
}

// A '<'-initiated span that is self-delimited within [i, le): an autolink
// (<scheme:...> / <addr@domain>) or inline HTML (<tag ...>, </tag>, <tag/>,
// <!-- ... -->). Returns the byte length of the span (covering '<'..'>'), 0 if
// none, or -1 in the CommonMark dialect for a scan truncated at `le`.
// *kind = TOK_AUTOLINK or TOK_HTML_INLINE on success.
static isize scan_angle(const u8 *d, isize i, isize le, u8 *kind, u8 cm) {
    if (cm) return scan_angle_cm(d, i, le, kind);

    // Comments, closing tags, and opening names followed by a tag delimiter
    // cannot be a supported URI/email autolink. Parse those first and carry the
    // name-end cursor into the HTML tail rather than scanning the name twice.
    if (i + 3 < le && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-')
        goto html_comment;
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

    // Autolink first: no whitespace or '<' inside, ends at '>'.
    {
        isize j = find_any4(d, i + 1, le, '>', '<', ' ', '\t');
        b32 has_at = find_any4(d, i + 1, j, '@', '@', '@', '@') < j;
        b32 has_colon = find_any4(d, i + 1, j, ':', ':', ':', ':') < j;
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

    // Ambiguous input was not an autolink; retry as Markdown's loose HTML.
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
            if (q != '"' && q != '\'') break; // '>' or '<': terminator
            e = find_any4(d, e + 1, le, q, q, q, q); // quoted attribute value may hold '>'
            if (e >= le) return 0;
            e += 1;
        }
        if (e < le && d[e] == '>') {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 1 - i;
        }
        return 0;
    }

html_comment:
    {
        isize e = i + 4;
        isize bound = le - 2; // e must stay < bound for d[e+1], d[e+2] to be in range
        while (e < bound) {
            e = find_any4(d, e, bound, '-', '-', '-', '-');
            if (e >= bound || (d[e + 1] == '-' && d[e + 2] == '>')) break;
            e += 1;
        }
        if (e + 2 < le) {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 3 - i;
        }
        return 0;
    }
}

// One indent unit at d[pos..]: 4 spaces, or 0-3 spaces followed by a tab
// (input is not detabbed). Returns bytes consumed, 0 if no full unit present.
static inline isize indent_unit(const u8 *d, isize pos, isize e) {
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

// List-item prefix: indent_unit plus the item's guarded 1-3-space fallback,
// sharing one scan so partial continuations do not walk their spaces twice.
static inline isize item_indent(const u8 *d, isize pos, isize e, u8 partial) {
    isize i = pos;
    while (i - pos < 4 && i < e && d[i] == ' ') i += 1;
    isize sp = i - pos;
    if (sp == 4) return sp;
    if (i < e && d[i] == '\t') return sp + 1;
    return partial < 4 && sp >= partial ? sp : 0;
}

typedef struct { const char *name; u8 len; } TagName;

// The Markdown dialect's block-tag whitelist. Its rule is mausmark's own: a
// block opened by one of these seeks the matching close tag, spanning blank
// lines, and only falls back to the first blank line when none turns up. Kept
// verbatim (decided 2026-09-11) -- the CommonMark type table below replaces it
// only under the flag.
static const TagName g_block_tags[] = {
    {"p", 1}, {"div", 3}, {"blockquote", 10}, {"pre", 3}, {"table", 5},
    {"dl", 2}, {"ol", 2}, {"ul", 2}, {"address", 7}, {"script", 6},
    {"noscript", 8}, {"form", 4}, {"fieldset", 8}, {"iframe", 6}, {"math", 4},
    {"ins", 3}, {"del", 3}, {"h1", 2}, {"h2", 2}, {"h3", 2}, {"h4", 2},
    {"h5", 2}, {"h6", 2}, {"hr", 2},
};

// CommonMark type 1: the four raw-text elements. Their block ends at a line
// holding ANY of the four close tags, not the one that opened it (verified
// against cmark: `<pre>` ... `</style>` terminates), and blank lines inside are
// content.
static const TagName g_cm_rawtext_tags[] = {
    {"pre", 3}, {"script", 6}, {"style", 5}, {"textarea", 8},
};

// CommonMark 0.31.2 section 4.6, start condition 6: the fixed list of 62
// tag names, checked directly against the specification. The block ends at
// the first blank line and ignores close tags. pre/script/style/textarea
// belong to type 1; del/ins/math/noscript are not in this list.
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

// Case-insensitive membership. Length is compared first, which prunes almost
// every candidate before a byte is read -- the reason 62 entries cost no more
// here than 24 did.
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
    if (d[i] == '!') return 1; // comment / declaration
    if (d[i] == '/') i += 1;      // closing tag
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

// Parse-time dialect rules, selected once for the block and inline passes.
// Zero-valued fields
// are the original Markdown behavior; CommonMark opts into its own rules.
typedef struct {
    const u8 *escapee;    // 256-byte table, 1 = escapable after a backslash
    u32 inline_mask;      // IM_* the tokenizer may emit at top level
    u8 flanking_cm;       // 0 = Markdown.pl's model, 1 = CommonMark left/right-flanking
    u8 fenced_code;       // backtick and tilde fences (CommonMark only)
    u8 custom_block;      // a lone '{' opens a raw `{...}` block
    u8 angle_cm;          // `<...>` follows CommonMark's tag/autolink grammar
                          // (scan_angle_cm) rather than Markdown's loose rule
    u8 para_interrupt_cm; // a block start on the next line ends an open depth-0
                          // paragraph (paragraph_interrupts). Markdown's paragraph
                          // is blank-delimited and swallows it as literal text
    u8 html_block_cm;     // CommonMark's 7 block types (html_block_type_cm)
                          // rather than Markdown's close-tag-seeking whitelist
    u8 list_cm;           // `)` as an ordered delimiter, a 9-digit cap, and a
                          // retained start number -- all CommonMark additions
    u8 indent_cm;         // logical-column container prefixes and tab consumption
    u8 atx_close_cm;      // an ATX closing '#' run must be preceded by
                          // whitespace; Markdown.pl strips any trailing run
    u8 emph_runs_cm;      // delimiter runs of any length, partially consumable,
                          // paired two at a time from the inner ends
    u8 code_span_all_sp;  // a code span of nothing but spaces keeps them all:
                          // the strip rule's own exception
    u8 break_backslash;   // a backslash at a line ending is a hard break, the
                          // second spelling alongside two trailing spaces.
                          // Markdown.pl has no such rule, so the default keeps
                          // the backslash literal
    u8 link_cm;           // inline destination/reference-label grammar and
                           // bracket deactivation follow CommonMark
    u8 escape_amp_raw;    // escaped '&' stays distinct from entity-decodable text
    u8 table_cell;        // table syntax removes pipe escapes even in raw fields
} ParseRules;

// Original Markdown: 4-space indented code is the only code block there is, and
// `{...}` is mausmark's own extension -- the braces original Markdown reserved.
//
// CommonMark has no `{...}` construct, so a parse that consumed one would not be
// parsing CommonMark: the braces are ordinary text there. Dropping IM_CURLY from
// the mask is what switches it off, and the tokenizer's existing mask test does
// the work -- no new branch in the byte loop.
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

// MmNodeType, REF_*, JOIN_* and AUX_* live in parser.h: they are the vocabulary a
// consumer needs to interpret MmNode's `type`, `level` and `aux`, and the flat
// array is useless without them.

// Longest run one node can address (text_len is 16-bit). Content past it is
// emitted as several chunks, sound only for split-eligible types -- and those
// are the only ones that can produce a run this long.
enum { CHUNK_MAX = 65535 };

// Nodes are emitted directly in preorder into the arena head.

// Everything the parse accumulates that is not a node.
typedef struct {
    Arena *a;
    isize n;                // nodes emitted so far == the next node's index
    const u8 *doc;          // document base; every text field is an offset into it
    isize doc_len;
    int has_refs;           // >=1 link reference definition present
} Emit;

// -----------------------------------------------------------------------------
// AST helpers.
// -----------------------------------------------------------------------------
// Index of a node in the arena-head array, and the count emitted so far.
static inline isize node_index(const Arena *a, const MmNode *n) {
    return (isize)(n - (const MmNode *)a->base);
}
// The running node count. Kept as a counter rather than re-derived from the
// arena pointers: it is read on every create and every subtree close, which on
// container-dense input is a few thousand times per document.
static inline isize node_total(const Emit *e) { return e->n; }

// A record is 16 bytes: build it whole and store it once rather than filling
// seven fields over pre-zeroed memory.
//
// always_inline on this and the other small per-line helpers: see bits_next in
// base.h.
// skip and node indices are signed 32-bit, even when the caller's native arena
// is larger. Nodes live only in the main arena's head, so mm_parse caps that
// arena at INT32_MAX records: an allocation fails before a count overflows,
// and no per-allocation check is needed. arena_array_size rejects a negative
// count.
static isize main_arena_cap(isize main_size) {
    if (main_size / (isize)sizeof(MmNode) > INT32_MAX)
        return (isize)((i64)INT32_MAX * (i64)sizeof(MmNode));
    return main_size;
}

static inline __attribute__((always_inline)) MmNode *reserve_nodes(Emit *e, isize count) {
    return arena_alloc_array_nozero(e->a, count, sizeof(MmNode));
}

// Repeating these helpers at all call sites exceeds the npm WASM budget.
// Native builds keep their existing fast paths.
#if defined(__wasm__) && defined(MAUSMARK_AST_ONLY)
#define MM_PARSER_HOT __attribute__((noinline))
#else
#define MM_PARSER_HOT inline __attribute__((always_inline))
#endif

static MM_PARSER_HOT MmNode *node_create(Emit *e, MmNodeType type) {
    MmNode *n = reserve_nodes(e, 1);
    if (!n) return NULL;
    e->n += 1;
    *n = (MmNode){.type = (u8)type, .skip = (i32)e->n}; // a leaf
    return n;
}

// The node's subtree is complete: everything emitted since it was created is a
// descendant, so one past the last of them is one past its subtree.
static inline void node_close(Emit *e, MmNode *n) {
    if (n) n->skip = (i32)e->n;
}

// Record a document slice on a node. Every string reaching here is already in
// document coordinates (the parser translates its copy buffer at emit time).
static inline void node_set_text(Emit *e, MmNode *n, String s) {
    if (!n) return;
    if (!s.data || s.len <= 0) { n->text_off = 0; n->text_len = 0; return; }
    n->text_off = (u32)(s.data - e->doc);
    n->text_len = (u16)(s.len > CHUNK_MAX ? CHUNK_MAX : s.len);
}

static MmNode *node_create_text(Emit *e, String text) {
    MmNode *n = node_create(e, MM_NODE_TEXT);
    node_set_text(e, n, text);
    return n;
}

// A TEXT node carrying a join code (see above).
static MmNode *node_create_join(Emit *e, String text, u8 join) {
    MmNode *n = node_create_text(e, text);
    if (n) n->level = join;
    return n;
}

// Emit one of a link's parts as a child of the currently-open LINK / IMAGE /
// MM_REF_DEF. These must be emitted before any content child (link text, image
// alt), so that a walk skipping the leading field run finds all of them; see
// node_link in document.c.
//
// `keep_empty` decides whether a present-but-zero-length field gets a node. The
// caller's `String` already carries the distinction -- a NULL `data` is "the
// source had none", a non-NULL `data` with `len == 0` is "the source had an
// empty one" -- because str_slice returns a pointer into the document even for a
// zero length. The node's existence is then the whole signal, which is what
// makes this representable at all.
static void emit_capped(Emit *e, String s, u8 type, u8 join);

static void emit_link_field(Emit *e, MmNodeType type, String s, int keep_empty) {
    if (!s.data || (s.len <= 0 && !keep_empty)) return;
    MmNode *n = node_create(e, type);
    if (!n) return;
    if (s.len <= CHUNK_MAX) {
        node_set_text(e, n, s);
        if (s.len == 0) n->text_off = (u32)(s.data - e->doc);
    } else {
        // One field, not sibling URL/TITLE nodes: consumers join its chunks.
        emit_capped(e, s, MM_NODE_TEXT, MM_JOIN_NONE);
        node_close(e, n);
    }
}

// A link's parts, in the fixed order MM_NODE_URL, MM_NODE_TITLE, MM_NODE_LABEL. Callers
// pass (String){0} for whichever the source did not have.
//
// The title keeps its empty form and the other two do not, because the title is
// the only one where empty and absent render differently: `[a](b "")` is
// title="" and `[a](b)` has no attribute at all. An empty url renders href=""
// either way, and an empty label cannot match a definition either way.
static inline __attribute__((always_inline)) void emit_link_fields(Emit *e, String url, String title, String label) {
    emit_link_field(e, MM_NODE_URL, url, 0);
    emit_link_field(e, MM_NODE_TITLE, title, 1);
    emit_link_field(e, MM_NODE_LABEL, label, 0);
}

// Slice of a node's text, for the few places that read it back.
static inline String emit_node_text(const Emit *e, const MmNode *n) {
    return (String){(u8 *)e->doc + n->text_off, n->text_len};
}

// =============================================================================
// Parser context. The block pass (parse_doc, below) owns block structure in one
// line-driven pass over the scan substrate; inline content is resolved per leaf
// (resolve_segs -> resolve_tokens) over the raw input, zero-copy where possible.
// The inline resolver needs the output arena plus a scratch arena for the
// transient token arrays of any re-tokenized nested spans (link text).
// =============================================================================
// One line's content span in document coordinates, prefix and leading
// whitespace already stripped. A inline run is a run of these.
typedef struct { u32 off, len; } Seg;   // content span, prefix/ws already stripped

typedef struct {
    Emit *e;              // node/link output
    Arena *arena;
    Arena *scratch;
    const ParseRules *dl;    // input dialect: escape set, flanking model
    int allow_break;  // emit hard breaks in text runs (see emit_text_run)
    // Byte-store mapping. `gd` is the inline run's store, which is either the document
    // itself (zero-copy, the common case) or the joined multi-line copy
    // resolve_segs builds so the inline scanner sees contiguous bytes. Every
    // string the resolver emits is translated back to `doc` coordinates here, at
    // emit time, using `segs` -- so the AST never points into the copy and no
    // registry has to reverse-map it afterwards.
    const u8 *doc;        // the document's bytes
    const u8 *gd;         // the inline run's byte store (== doc when segs is NULL)
    const Seg *segs;      // segments the copy was joined from; NULL if zero-copy
    isize nseg;
    // Document newline bitmap, for finding line ends in a text run without
    // walking its bytes. Indexes `doc`, so it is usable only on the zero-copy
    // path -- see next_line_end.
    const u64 *nl;
#ifdef BENCH_STATS
    isize first_nl;        // first newline already found by leaf classification
#endif
    int multiline;        // this leaf spans more than one source line
    int ws_at_nl;         // some line end in this leaf has whitespace before it
    int no_inner_link;    // resolving link text: images form, links do not
    int nest_depth;       // resolver recursion into nested inline containers: brace
                          // spans (Markdown), image descriptions (CommonMark)
    const Token *tk_end;  // end of the whole token array this run resolves from,
                          // past any sub-range a nested call was handed
    // Work left for brace-span lookahead in this leaf, shared by nested
    // resolvers; NULL is unlimited. The two brace lookaheads call each other
    // and their answers depend on the caller, so they cannot be recorded the
    // way bracket pairs are, and `![{` repeated with a few closers after it
    // costs exponential time. Once the allowance is spent every remaining '{'
    // in the leaf is literal; links still form.
    isize *brace_fuel;
    // Trace of the last line-end search: no '\n' in [nl_lo, nl_hi), and when
    // nl_found, one at nl_hi. Brace lookahead asks for the line end at every
    // '{', and on a long line each search would walk the rest of it.
    isize nl_lo, nl_hi;
    int nl_found;
} Parser;

// Bound for Parser.nest_depth. Brace spans and parsed image descriptions never
// occur in the same dialect, so they share it.
enum { NEST_DEPTH_MAX = 32 };

static int is_blank(String s) {
    for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    return 1;
}

// Setext underline: a line of one or more identical '='/'-' and nothing else.
// 1 for h1, 2 for h2, 0 otherwise.
//
// Any length, including a single character. Original Markdown's _DoHeaders is
// `\n=+[ \t]*\n+` / `\n-+[ \t]*\n+` -- one or more -- and its ATX rule right below
// is `\#{1,6}`, so the underline was left unbounded on purpose. An earlier `>= 3`
// here came from the documentation's examples (`=============`), not its prose or
// its code; same mistake as the 4-space list-nesting figure. Do not re-derive 3.
static inline __attribute__((always_inline)) int setext_underline(String line) {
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

// A line that is nothing but a closed quoted/paren title (any leading ws):
// the optional continuation line of a link definition.
static int parse_title_line(String line, String *title) {
    int i = 0;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    if (i >= line.len) return 0;
    u8 q = line.data[i];
    if (q != '"' && q != '\'' && q != '(') return 0;
    u8 close = q == '(' ? ')' : q;
    i += 1;
    int ts = i;
    i = (int)find_any4(line.data, i, line.len, close, close, close, close);
    if (i >= line.len) return 0;
    *title = str_slice(line, ts, i - ts);
    i += 1;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    return i >= line.len;
}

// Scan a destination without normalizing it: AST/formatter users need the raw
// source spelling. Parentheses nest in bare destinations; a backslash protects
// Markdown punctuation (including a closing delimiter).
static int scan_destination(String s, int i, int require_close, String *url, String *title, int *end,
                            const ParseRules *dl) {
    *title = (String){0};
    if (i >= s.len) return 0;
    int inline_cm = require_close && dl->link_cm;
    if (s.data[i] == '<') {
        int start = ++i;
        for (;;) {
            i = (int)find_any4(s.data, i, s.len, '>', '\\', inline_cm ? '\n' : '>', '\\');
            if (i >= s.len || s.data[i] == '>') break;
            if (inline_cm && s.data[i] == '\n') return 0;
            i += (i + 1 < s.len && dl->escapee[s.data[i + 1]]) ? 2 : 1; // '\' escape, else literal
        }
        if (i >= s.len) return 0;
        *url = str_slice(s, start, i - start);
        i += 1;
    } else {
        int start = i, depth = 0;
        // Fast path: a destination with no '(' or '\' before the first
        // terminator {space, tab, ')', CM inline newline} has no nesting or
        // escapes, so the SIMD terminator scan lands where the byte loop would. Only
        // fall to the scalar walk when a complex byte actually precedes the
        // terminator (nested parens, escaped delimiter, space inside parens).
        isize term = find_any4(s.data, i, s.len, ' ', '\t', ')', inline_cm ? '\n' : ')');
        isize cplx = find_any4(s.data, i, term, '\\', '(', '\\', '(');
        if (cplx >= term) {
            i = (int)term;
        } else {
            for (i = start; i < s.len; i += 1) {
                u8 c = s.data[i];
                if (c == '\\' && i + 1 < s.len && dl->escapee[s.data[i + 1]]) { i += 1; continue; }
                if (inline_cm && c == '\n') {
                    if (depth != 0) return 0;
                    break;
                }
                if (c == '(') { depth += 1; continue; }
                if (c == ')') {
                    if (depth == 0) break;
                    depth -= 1;
                    continue;
                }
                if ((c == ' ' || c == '\t') && depth == 0) break;
            }
        }
        // An empty destination is valid for an inline link: [text]().
        if ((i == start && !(require_close && i < s.len && s.data[i] == ')')) || depth != 0) return 0;
        *url = str_slice(s, start, i - start);
    }
    int after_url = i;
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t' || (inline_cm && s.data[i] == '\n'))) i += 1;
    if (i < s.len && s.data[i] != ')') {
        // A reference definition requires a separator before its title.
        // Inline links have a different grammar; Markdown.pl keeps its own.
        if (dl->link_cm && !require_close && i == after_url) return 0;
        u8 q = s.data[i];
        if (q != '"' && q != '\'' && q != '(') return 0;
        u8 close = q == '(' ? ')' : q;
        int start = ++i;
        for (;;) {
            i = (int)find_any4(s.data, i, s.len, close, '\\', close, '\\');
            if (i >= s.len || s.data[i] == close) break;
            i += (i + 1 < s.len && dl->escapee[s.data[i + 1]]) ? 2 : 1; // '\' escape, else literal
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

// The CommonMark reference label cannot contain an unescaped '['. Its closing
// ']' may be escaped, so unlike the Markdown.pl scan it is not always the first
// ']' byte. Shared by reference uses and definitions to keep their grammar equal.
static int ref_label_end(String s, int i, const ParseRules *dl) {
    if (!dl->link_cm) return (int)find_any4(s.data, i, s.len, ']', ']', ']', ']');
    for (; i < s.len; i += 1) {
        if (s.data[i] == '\\' && i + 1 < s.len && dl->escapee[s.data[i + 1]]) { i += 1; continue; }
        if (s.data[i] == '[') return (int)s.len;
        if (s.data[i] == ']') return i;
    }
    return (int)s.len;
}

// Parse "[id]: url \"title\"" (id up to 3 spaces indent). Returns 1 on match.
// The title may instead sit alone on `next`; *used_next reports that.
static int parse_link_def(String line, String next, String *id, String *url,
                          String *title, int *used_next, const ParseRules *dl) {
    *used_next = 0;
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i += 1;
    if (i > 3) return 0; // 4+ spaces is an indented code block, not a definition
    if (i >= line.len || line.data[i] != '[') return 0;
    i += 1;
    int id_start = i;
    i = ref_label_end(line, i, dl);
    if (i >= line.len) return 0;
    *id = str_slice(line, id_start, i - id_start);
    if (dl->link_cm) {
        int nonspace = 0;
        for (int k = id_start; k < i; k += 1)
            if (line.data[k] != ' ' && line.data[k] != '\t') { nonspace = 1; break; }
        if (!nonspace) return 0;
    }
    i += 1; // ]
    if (i >= line.len || line.data[i] != ':') return 0;
    i += 1; // :
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;

    int end = 0;
    if (!scan_destination(line, i, 0, url, title, &end, dl)) return 0;
    i = end;
    if (i >= line.len) {
        // Bare url: the title may follow alone on the next line.
        if (parse_title_line(next, title)) *used_next = 1;
        return 1;
    }
    return i == line.len;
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

// A CM definition may put its destination on the next line and may wrap a
// label or title. Probe without emitting anything: on failure the block parser
// must be able to reprocess every line as ordinary content. This raw-slice path
// is for prefix-free source; prefixed containers need per-line source chunks.
static int scan_ref_def_cm(String doc, isize start, CmRefDef *out, const ParseRules *dl) {
    isize n = doc.len, i = start, lead = 0;
    while (i < n && doc.data[i] == ' ' && lead < 4) { i += 1; lead += 1; }
    if (lead > 3 || i >= n || doc.data[i++] != '[') return 0;
    isize label = i, count = 0;
    int nonspace = 0;
    for (; i < n && count <= 999; i += 1, count += 1) {
        u8 c = doc.data[i];
        if (c == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) {
            i += 1; count += 1; nonspace = 1; continue;
        }
        if (c == '[') return 0;
        if (c == ']') break;
        if (c == '\n') {
            isize j = i + 1;
            while (j < n && (doc.data[j] == ' ' || doc.data[j] == '\t')) j += 1;
            if (j >= n || doc.data[j] == '\n') return 0;
            // A block opener cannot be the next logical label line. In a
            // container view, matched prefixes have already been stripped;
            // an unmatched quote marker must not be swallowed as label text.
            if (doc.data[j] == '>') return 0;
        } else if (c != ' ' && c != '\t') nonspace = 1;
    }
    if (i >= n || count > 999 || !nonspace || i + 1 >= n || doc.data[i + 1] != ':') return 0;
    String id = {(u8 *)doc.data + label, i - label};
    i += 2;
    while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    if (i < n && doc.data[i] == '\n') {
        i += 1;
        while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    }
    if (i >= n || doc.data[i] == '\n') return 0;
    isize ds = i, de = 0;
    if (doc.data[i] == '<') {
        ds = ++i;
        for (; i < n && doc.data[i] != '\n'; i += 1) {
            if (doc.data[i] == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) { i += 1; continue; }
            if (doc.data[i] == '>') break;
        }
        if (i >= n || doc.data[i] != '>') return 0;
        de = i;
        i += 1;
    } else {
        int depth = 0;
        for (; i < n; i += 1) {
#if defined(__aarch64__)
            // Short destinations stay scalar. On longer ones, skip ordinary
            // bytes in bounded chunks; escapes, nesting, and line endings
            // still use the rules below.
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
            if ((c == ' ' || c == '\t' || c == '\n') && depth == 0) break;
            if (c == '\n') return 0;
        }
        if (depth || ds == i) return 0;
        de = i;
    }
    String url = {(u8 *)doc.data + ds, de - ds};
    int had_space = 0;
    while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) { i += 1; had_space = 1; }
    String title = {0};
    isize bare_end = i < n && doc.data[i] == '\n' ? i + 1 : n;
    int title_on_next = 0;
    if (i < n && doc.data[i] != '\n') {
        if (!had_space) return 0;
    } else if (i < n && doc.data[i] == '\n') {
        isize next = i + 1;
        while (next < n && (doc.data[next] == ' ' || doc.data[next] == '\t')) next += 1;
        if (next < n && (doc.data[next] == '"' || doc.data[next] == '\'' || doc.data[next] == '(')) {
            i = next;
            title_on_next = 1;
        }
    }
    if (i < n && (doc.data[i] == '"' || doc.data[i] == '\'' || doc.data[i] == '(')) {
        u8 close = doc.data[i] == '(' ? ')' : doc.data[i];
        isize ts = ++i;
        for (; i < n; i += 1) {
            if (doc.data[i] == '\\' && i + 1 < n && dl->escapee[doc.data[i + 1]]) { i += 1; continue; }
            if (doc.data[i] == close) break;
            if (doc.data[i] == '\n') {
                isize j = i + 1;
                while (j < n && (doc.data[j] == ' ' || doc.data[j] == '\t')) j += 1;
                if (j >= n || doc.data[j] == '\n') {
                    if (title_on_next) goto title_not_part_of_definition;
                    return 0;
                }
            }
        }
        if (i >= n) {
            if (title_on_next) goto title_not_part_of_definition;
            return 0;
        }
        title = (String){(u8 *)doc.data + ts, i - ts};
        i += 1;
        while (i < n && (doc.data[i] == ' ' || doc.data[i] == '\t')) i += 1;
    }
    if (i < n && doc.data[i] != '\n') {
        if (title_on_next) goto title_not_part_of_definition;
        return 0;
    }
    *out = (CmRefDef){id, url, title, i < n ? i + 1 : n};
    return 1;
title_not_part_of_definition:
    *out = (CmRefDef){id, url, {0}, bare_end};
    return 1;
}

// -----------------------------------------------------------------------------
// HTML block body scan (raw bridge; the ENTRY decision is is_html_block_start,
// called from parse_doc — this only finds where the block ends, spanning
// interior blanks for named tags).
// -----------------------------------------------------------------------------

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

// Type 1's end condition: ANY of the four raw-text close tags, wherever it sits
// on the line -- not the one that opened the block.
static int line_has_rawtext_close(String line) {
    for (isize t = 0; t < countof(g_cm_rawtext_tags); t += 1) {
        String nm = {(u8 *)g_cm_rawtext_tags[t].name, g_cm_rawtext_tags[t].len};
        for (int i = 0; i + 2 + (int)nm.len < (int)line.len + 1; i += 1)
            if (close_tag_at(line, i, nm)) return 1;
    }
    return 0;
}

static int line_has_close_tag(String line, String name, int anywhere) {
    if (!anywhere) {
        int i = 0;
        while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
        return close_tag_at(line, i, name);
    }
    for (int i = 0; i + 2 + (int)name.len < line.len + 1; i += 1) {
        if (close_tag_at(line, i, name)) return 1;
    }
    return 0;
}

// Trace of earlier close-tag seeks, one per block tag name. A named block
// looks past blank lines for its close tag at a line start, and without one
// falls back to ending at the first blank line. Unrecorded, every unclosed
// `<div>` would walk to the end of the document for an answer the previous one
// already had. `at` is the first line start at or after `from` whose line opens
// with the close tag (its line ending at `at_end`), or the document length when
// there is none. Zero-initialized means nothing known: `from` is never 0,
// because the seek starts after the block's own first line.
typedef struct { isize from, at, at_end; } CloseSeek;
typedef struct { CloseSeek tag[sizeof g_block_tags / sizeof *g_block_tags]; } CloseSeeks;

// Consume an HTML block starting at `start` (input offset). Walks lines via the
// newline bitmap; sets *pos_out to where parsing resumes and returns the node.
// Append `s` to parent as one or more `type` chunks, none over CHUNK_MAX. `join`
// belongs to the first chunk only: the split is how the run is spelled, not
// extra content. Capping here rather than during the flat conversion is what
// keeps that conversion 1:1, and a 1:1 conversion is what lets skip survive it
// unchanged -- inserting a node would shift every index after it.
// The whole of an ordinary text node, in one store. Returns it so the emitter
// can stamp a fact about the slice (see text_aux); NULL when the arena is
// exhausted, and every other caller ignores the return.
static inline __attribute__((always_inline)) MmNode *emit_one(Emit *e, String s, u8 type, u8 join) {
    MmNode *n = reserve_nodes(e, 1);
    if (!n) return NULL;
    u32 off = 0; u16 len = 0;
    if (s.data && s.len > 0) {
        off = (u32)(s.data - e->doc);
        len = (u16)(s.len > CHUNK_MAX ? CHUNK_MAX : s.len);
    }
    e->n += 1;
    *n = (MmNode){.type = type, .level = join, .skip = (i32)e->n,
                  .text_off = off, .text_len = len};
    return n;
}

// Only oversized runs reach this check. If the cap bisects a valid UTF-8
// sequence, move it back to the lead byte (at most three bytes). Malformed
// sequences keep the byte cap: never scan an unbounded continuation run or
// drop/repair source bytes. There is at least CHUNK_MAX - 3 bytes of progress.
static isize capped_chunk_size(String s) {
    if (s.len <= CHUNK_MAX) return s.len;
    isize lead = CHUNK_MAX;
    if ((s.data[lead] & 0xC0) != 0x80) return CHUNK_MAX;
    while (lead > CHUNK_MAX - 3 && (s.data[lead] & 0xC0) == 0x80) lead -= 1;
    u32 cp;
    int used = cm_flank_utf8_next(s, lead, &cp);
    return used > 0 && lead + used > CHUNK_MAX ? lead : CHUNK_MAX;
}

static void emit_capped(Emit *e, String s, u8 type, u8 join) {
    if (s.len <= CHUNK_MAX) { emit_one(e, s, type, join); return; } // the common case
    isize off = 0;
    do {
        isize take = capped_chunk_size((String){s.data + off, s.len - off});
        MmNode *n = node_create(e, type);
        if (!n) return;
        n->level = off == 0 ? join : (u8)MM_JOIN_NONE;
        node_set_text(e, n, (String){s.data + off, take});
        off += take;
    } while (off < s.len);
}

// CommonMark HTML block types 2-5 all end at a literal string rather than at a
// blank line, which is what separates them from the tag-whitelist type: a
// licence comment with a blank paragraph inside it is one block, not two.
//
//   type 2  <!--        ends at  -->
//   type 3  <?          ends at  ?>
//   type 4  <! + letter ends at  >
//   type 5  <![CDATA[   ends at  ]]>
//
// Returns the ender for the line, or an empty String if this is not one of them.
// Type 1 (<pre / <script / <style / <textarea) has the same shape but is left to
// the fuller HTML-block work, since it also needs the whitelist type separated
// from the close-tag scan.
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

// Which CommonMark HTML block type `first` opens, or 0 for none. The number is
// carried rather than collapsed to an ender because the three groups terminate
// three different ways: type 1 on any raw-text close tag, types 2-5 on a
// literal string, types 6 and 7 on a blank line.
//
// `in_paragraph` suppresses type 7, the one start condition of the seven that
// cannot interrupt an open paragraph. Everything else about type 7 is the same
// as type 6, including its ender.
static int html_block_type_cm(String first, int in_paragraph) {
    if (first.len < 2 || first.data[0] != '<') return 0;
    // Types 2-5 are exactly the `<!` / `<?` openers html_block_ender matches,
    // so it is the classifier for them as well as the source of their ender.
    if (first.data[1] == '!' || first.data[1] == '?') return html_block_ender(first).len ? 2 : 0;

    isize i = 1;
    b32 closing = first.data[i] == '/';
    if (closing) i += 1;
    if (i >= first.len || !char_is_alpha(first.data[i])) return 0;
    isize s = i;
    i += 1;
    while (i < first.len && (char_is_alnum(first.data[i]) || first.data[i] == '-')) i += 1;
    String name = str_slice(first, s, i - s);

    // What may follow a type 1 or 6 tag name: whitespace, '>', '/>', or the end
    // of the line. `<pretend>` and `<div"x>` are therefore neither.
    b32 delim = i >= first.len || first.data[i] == ' ' || first.data[i] == '\t' ||
                first.data[i] == '>' ||
                (first.data[i] == '/' && i + 1 < first.len && first.data[i + 1] == '>');
    if (delim) {
        if (!closing && tag_in(g_cm_rawtext_tags, countof(g_cm_rawtext_tags), name)) return 1;
        if (tag_in(g_cm_block_tags, countof(g_cm_block_tags), name)) return 6;
    }

    if (in_paragraph) return 0;
    // Type 7: one complete open or closing tag and nothing but whitespace after
    // it. scan_angle_cm already is that grammar, so this is a reuse rather than
    // a second parser -- and a type-1 name cannot reach here, because with a
    // delimiter it returned 1 above and without one the tag does not parse.
    u8 kind = 0;
    isize alen = scan_angle_cm(first.data, 0, first.len, &kind);
    if (alen <= 0 || kind != (u8)TOK_HTML_INLINE) return 0;
    for (isize j = alen; j < first.len; j += 1)
        if (first.data[j] != ' ' && first.data[j] != '\t') return 0;
    return 7;
}

// Does `line` contain `ender`? The block ends at the end of whichever line does.
static int line_has_ender(String line, String ender) {
    for (isize i = 0; i + ender.len <= line.len; i += 1) {
        isize j = 0;
        while (j < ender.len && line.data[i + j] == ender.data[j]) j += 1;
        if (j == ender.len) return 1;
    }
    return 0;
}

// `type` is the CommonMark block type html_block_type_cm returned (1-7), or 0
// for the Markdown dialect's own close-tag-seeking rule.
static MmNode *parse_html_block(Emit *e, String input, const u64 *nl, isize start, isize *pos_out,
                               int type, MmNodeType node_type, CloseSeeks *seeks) {
    const u8 *d = input.data;
    isize n = input.len;
    MmNode *html = node_create(e, node_type);
    if (!html) { *pos_out = start; return NULL; }
    isize first_end = bits_next(nl, start, n);
    String first = {(u8 *)d + start, first_end - start};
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

    // Types 1, 6 and 7 each scan lines to a condition of their own; they share
    // one loop because the only difference is when to stop and whether a blank
    // line is content. Types 2-5 fall through to the literal-ender loop below,
    // which they already had.
    if (type == 1 || type == 6 || type == 7) {
        isize pos = start;
        isize end = start;
        while (pos < n) {
            isize line_start = pos;
            isize le = bits_next(nl, pos, n);
            String line = {(u8 *)d + pos, le - pos};
            pos = le < n ? le + 1 : n;
            if (is_blank(line)) {
                // Types 6 and 7 end here, and the blank line belongs to
                // whatever comes next, so rewind past it.
                if (type != 1) { pos = line_start; break; }
                // A raw-text block owns this line, including its newline. At
                // EOF, dropping it changes `<pre>\n\n` into `<pre>\n`.
                end = le < n ? le + 1 : le;
                continue;   // type 1: a blank line is raw-text content
            }
            end = line_start + line.len;
            if (type == 1 && line_has_rawtext_close(line)) break;
        }
        String body = str_slice(input, start, end - start);
        if (body.len > CHUNK_MAX) {
            emit_capped(e, body, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
            node_close(e, html);
        } else {
            node_set_text(e, html, body);
        }
        *pos_out = pos;
        return html;
    }

    // Types 2-5: scan for the literal ender, blank lines included. Checked
    // before the named-tag path because `<!` never has a tag name.
    String ender = html_block_ender(first);
    if (ender.len) {
        isize pos = start;
        isize end = start;
        while (pos < n) {
            isize le = bits_next(nl, pos, n);
            String line = {(u8 *)d + pos, le - pos};
            // The slice stops at the line's end, not past its newline: a node is
            // lines, and the newline that separates this block from the next is
            // the renderer's to emit (blk_cr). Interior newlines are content and
            // stay, which is what render.c relies on for block-level HTML.
            end = pos + line.len;
            if (type && is_blank(line) && le < n) end += 1;
            pos = le < n ? le + 1 : n;
            if (line_has_ender(line, ender)) break;
        }
        String body = str_slice(input, start, end - start);
        if (body.len > CHUNK_MAX) {
            emit_capped(e, body, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
            node_close(e, html);
        } else {
            node_set_text(e, html, body);
        }
        *pos_out = pos;
        return html;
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
            if (j == name.len) { seek = &seeks->tag[t]; break; }
        }
    }
    isize seek_from = first_end < n ? first_end + 1 : n; // lines after the first
    while (pos < n) {
        isize line_start = pos;
        // Past the first blank line the answer no longer depends on this
        // block, only on the lines ahead: take it from the trace when it
        // covers this position.
        if (seek && blank_end >= 0 && seek->from && line_start >= seek->from && line_start <= seek->at) {
            if (seek->at < n) {
                found = 1;
                end = seek->at_end;
                pos = seek->at_end < n ? seek->at_end + 1 : n;
            }
            if (seek_from < seek->from) seek->from = seek_from;
            seek = NULL;
            break;
        }
        isize le = bits_next(nl, pos, n);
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
        if (has_close && line_has_close_tag(line, name, (int)opening)) {
            found = 1;
            if (seek && !opening) *seek = (CloseSeek){seek_from, line_start, end};
            seek = NULL;
            break;
        }
        opening = 0;
    }
    if (seek && seek_from < n) *seek = (CloseSeek){seek_from, n, n};
    if (has_close && !found && blank_end >= 0) {
        end = blank_end;
        pos = blank_pos;
    }
    // An HTML block longer than one flat-AST node can address becomes chunk
    // children; the renderers already read MM_NODE_HTML_BLOCK either way (own slice, or
    // the concatenation of its children).
    String body = str_slice(input, start, end - start);
    if (body.len > CHUNK_MAX) {
        emit_capped(e, body, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
        node_close(e, html);
    } else {
        node_set_text(e, html, body);
    }
    *pos_out = pos;
    return html;
}

// -----------------------------------------------------------------------------
// Inline tokenization. A paragraph collects its lines as source segments; at
// flush they are tokenized for inline resolution. Source-contiguous top-level
// continuation lines are one
// segment and stay zero-copy. Container prefixes make disjoint segments; only
// constructs that need a joined byte view copy those into the arena.
// -----------------------------------------------------------------------------


// The assembled inline run: token array `t[0..n)` sliced against byte store `D`,
// content spanning byte offsets [start, end) (in D coordinates). `dlen`/`sp` describe
// the whole byte store (length + special bitmap) so a nested span (link text)
// can be re-tokenized in place with a reduced mask.
typedef struct {
    const u8 *D;
    isize start;
    isize end;
    Token *t;
    isize n;
    isize dlen;
    const u64 *sp;
} InlineTokens;

// Trim whitespace off the inline run's outer edges. No token starts on a
// whitespace byte, so the edges are text and a byte walk is exact.
static void inline_trim(InlineTokens *g) {
    isize o = g->start, e = g->end;
    while (o < e && (g->D[o] == ' ' || g->D[o] == '\t')) o += 1;
    while (e > o && (g->D[e - 1] == ' ' || g->D[e - 1] == '\t')) e -= 1;
    g->start = o;
    g->end = e;
}

// Index of the TOK_CODE that closes the code span opened at tk[i] (the next
// equal-length backtick run), or n if the run never closes. Single source of
// truth for code-span matching, shared by the zero-copy pre-scan below and the
// resolver, so the two agree on where a span ends.
static inline isize code_span_match(Token *tk, isize n, isize i) {
    isize j = i + 1;
    while (j < n && !(tk[j].kind == (u8)TOK_CODE && tk[j].len == tk[i].len)) j += 1;
    return j;
}

// Index of the TOK_LINK_CLOSE that closes the bracket opened by token `i`, or n
// if there is none before `end_off`. Two things a plain byte scan for the first
// ']' cannot do:
//
//   - Depth-count nested brackets, so `[link [foo [bar]]](/uri)` matches the
//     outer ']' and takes the whole text, instead of stopping at the first inner
//     one. It also means a '[' with no ']' of its own stays literal rather than
//     stealing a nested link's: `[link [bar](/uri)`.
//   - Skip whole code spans, because a code span binds tighter than a bracket
//     (CommonMark). That is what makes "[foo`](/uri)`" a code span holding
//     "](/uri)" rather than a link.
//   - Skip an autolink's or inline tag's whole range. This used to need no
//     handling -- each span was one token, so a ']' inside one was never lexed --
//     but a tag body holding a backtick is now lexed through, so a code span can
//     claim those bytes (#343, #345). A ']' in such a body would otherwise close
//     the bracket: `[a <b c="`">](/uri) `z`` is a link in CommonMark.
//
// `i` may be the TOK_BANG of an image, whose '[' is the next token: start past
// it, or the scan would count the image's own bracket as a nested one.
static isize bracket_close(Parser *p, const u8 *D, Token *tk, isize n,
                           isize i, isize end, u32 mask, int budget, int in_brace);
static isize link_close_match(Token *tk, isize n, isize i, isize end_off) {
    return bracket_close(NULL, NULL, tk, n, i, end_off, 0, 0, 0);
}

// Check the explicit [label] suffix of a reference candidate without allocating
// nodes. Keep the same gap and label grammar as parse_link_slice.
static isize ref_suffix_end(const u8 *D, isize after, isize end, const ParseRules *dl) {
    if (!dl->link_cm) while (after < end && D[after] == ' ') after += 1;
    if (after >= end || D[after] != '[') return 0;
    String label = {(u8 *)D + after + 1, end - after - 1};
    int close = ref_label_end(label, 0, dl);
    return close < label.len && label.data[close] == ']' ? after + 2 + close : 0;
}

// Remember query starts hidden by a probe's skip. The mark is conservative and
// lasts for this token stream: a false positive only causes another probe.
static void probe_mark_skipped(Token *tk, isize first, isize last) {
    for (isize k = first; k < last; k += 1)
        if (tk[k].kind == (u8)TOK_LINK_OPEN) tk[k].flags |= TOKF_PROBE_SKIPPED;
}

// A formed inner inline link deactivates the outer '[' under CommonMark. Probe
// only the outer text, without creating nodes. Skip code and angle spans just
// as link_close_match does so their brackets stay inert.
typedef struct {
    isize no_end, witness, witness_end;
} LinkProbe;

static __attribute__((noinline)) int has_inner_link(const u8 *D, Token *tk, isize n,
                                  isize open, isize outer_close, const ParseRules *dl,
                                  int reference, LinkProbe *cache) {
    isize end = (isize)tk[outer_close].off;
    // Query openers advance monotonically in this resolve_tokens call.
    if (dl->link_cm && !(tk[open].flags & TOKF_PROBE_SKIPPED)) {
        if (outer_close <= cache->no_end) return 0;
        if (open < cache->witness && end >= cache->witness_end) return 1;
    }
    for (isize j = open + 1; j < outer_close; j += 1) {
        if (tk[j].kind == (u8)TOK_CODE) {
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
            // A Markdown image description is literal: skip it whole. A
            // CommonMark one is resolved, so scan into it.
            if (j > open && tk[j - 1].kind == (u8)TOK_BANG &&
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
                if (!scan_destination(body, 0, 1, &url, &title, &used, dl)) continue;
                until = after + 2 + used;
            }
            cache->witness = j;
            cache->witness_end = until;
            return 1;
        }
    }
    cache->no_end = outer_close;
    return 0;
}

// A zero-copy multi-line inline run can't serve constructs that need the joined
// byte view: a code span whose closer sits on a later line (its slice would
// carry the next line's container prefix), a link whose "](...)" completion
// is not on its own line, and a '<' retry (scan_angle scans raw bytes past the
// seam). Detect them on the assembled token array — TOKF_SEAM marks the line
// boundaries — and send those runs to the copy path. Conservative failures
// only cost the copy, not correctness.
static int inline_zero_copy_ok(const u8 *d, isize dlen, Token *tk, isize n) {
    for (isize i = 0; i < n;) {
        Token t = tk[i];
        if (t.kind == (u8)TOK_ANGLE_OPEN) return 0;
        if (t.kind == (u8)TOK_AUTOLINK || t.kind == (u8)TOK_HTML_INLINE) {
            // Hop the span's body for the same reason the resolver does: a
            // backtick lexed inside it could otherwise pair within this line and
            // hide a real opener whose closer is across a seam, which would
            // wrongly clear this inline run for the zero-copy path.
            isize endo = (isize)t.off + t.len;
            i += 1;
            while (i < n && (isize)tk[i].off + (isize)tk[i].len <= endo) i += 1;
            continue;
        }
        if (t.kind == (u8)TOK_CODE) {
            // An escaped tick cannot open (TOKF_ESCAPED), so it opens no span
            // here either -- it is only ever a candidate closer.
            isize j = (t.flags & TOKF_ESCAPED) ? n : code_span_match(tk, n, i);
            if (j < n) {
                for (isize s = i + 1; s < j; s += 1) if (tk[s].flags & TOKF_SEAM) return 0;
                i = j + 1;
            } else {
                i += 1;
            }
            continue;
        }
        if (t.kind == (u8)TOK_LINK_OPEN || t.kind == (u8)TOK_BANG) {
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
                }
            }
            if (close < 0) return 0;
            isize after = (isize)(tk[close].off + tk[close].len);
            if (after < dlen && d[after] == '(') {
                isize q = close + 1;
                while (q < lend && tk[q].kind != (u8)TOK_PAREN_CLOSE) q += 1;
                if (q >= lend) return 0;
            }
        }
        i += 1;
    }
    return 1;
}


// Forward decl: the resolver re-tokenizes link text (defined below).
static isize scan_inline(String input, isize off, isize len, const u64 *sp,
                         Token *t, isize count, u32 mask,
                         const ParseRules *dl, int seg_has_next);

// -----------------------------------------------------------------------------
// Token-driven inline resolver: consumes the inline run's tokens with a delimiter
// stack, building the inline node subtree.
// -----------------------------------------------------------------------------

// Build a link/image from a slice starting at '[' or '!['. Sets *consumed to the
// bytes used and returns the node, or NULL when there is no closing ']'.
// -----------------------------------------------------------------------------
// Copy-coordinate translation.
//
// On the copy path the inline run's store is segs[0] bytes, a '\n' seam, segs[1]
// bytes, a seam, ... Each seam byte IS the real document newline at
// segs[i].off + segs[i].len, so it merges onto the end of the preceding
// segment's run. What is *absent* from the copy is the gap between segments --
// the next line's stripped indent or blockquote marker -- so a run never spans
// one: a copy range that straddles a seam maps to several disjoint document
// ranges, and one that stays inside a segment maps to exactly one.
// -----------------------------------------------------------------------------
typedef void (*SegRunFn)(void *ctx, u32 off, u32 len);

static void seg_visit_runs(const Seg *segs, isize nseg, isize cs, isize ce,
                           SegRunFn fn, void *ctx) {
    isize pos = 0;
    u32 pend_off = 0, pend_len = 0;
    int have_pend = 0;
    for (isize i = 0; i < nseg && pos < ce; i += 1) {
        Seg sg = segs[i];
        // The seam is the source newline immediately after this segment, so it
        // belongs to the same mapped range. Only stripped prefixes create gaps.
        isize seg_cs = pos, seg_ce = pos + sg.len + (i + 1 < nseg);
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

// Translate a String that slices the inline run's store into the document slice it
// came from. Identity on the zero-copy path. For an *atomic* field (a link's
// url/title/label, a ref-def id) a value spanning a stripped-prefix gap has no
// single document range and comes back absent. Multiline reference-definition fields
// use separate source-backed children instead of passing through this helper.
typedef struct { u32 off; u32 len; int n; } OneRun;
static void one_run_cb(void *ctx_, u32 off, u32 len) {
    OneRun *r = ctx_;
    if (r->n == 0) { r->off = off; r->len = len; }
    r->n += 1;
}

static String p_doc(const Parser *p, String s) {
    if (!p->segs || !s.data) return s;
    // Empty fields visit no runs. Map their position separately, preserving both
    // source provenance and the distinction between an empty and absent title.
    if (s.len == 0) {
        isize at = s.data - p->gd;
        for (isize i = 0; i < p->nseg; i += 1) {
            Seg sg = p->segs[i];
            if (at <= (isize)sg.len) return (String){(u8 *)p->doc + sg.off + at, 0};
            at -= (isize)sg.len + 1; // skip this segment and its newline seam
        }
        return (String){0}; // outside the joined store
    }
    OneRun r = {0, 0, 0};
    seg_visit_runs(p->segs, p->nseg, s.data - p->gd, s.data - p->gd + s.len, one_run_cb, &r);
    if (r.n != 1) return (String){0};
    return (String){(u8 *)p->doc + r.off, r.len};
}

// Emit [ro, re) of the inline run's store as TEXT chunk children of `parent`, each one
// a verbatim document slice. On the copy path a range spanning a seam becomes
// several chunks; `join` applies to the first only, since the split is just how
// the range is spelled, not extra content.
// Whether this leaf's chunks may be merged back into one slice by a consumer
// that would otherwise have to strip per line (see MM_TEXT_NO_WS_NL). Answered once
// per leaf in resolve_segs and stamped where a chunk is born, because a run
// becomes several nodes the caller never gets pointers to.
static inline i16 text_aux(const Parser *p, u8 type) {
    return (type == (u8)MM_NODE_TEXT && !p->ws_at_nl) ? (i16)MM_TEXT_NO_WS_NL : 0;
}

typedef struct { Parser *p; u8 type; u8 join; } ChunkCtx;
static void emit_chunk_cb(void *ctx_, u32 off, u32 len) {
    ChunkCtx *e = ctx_;
    String s = {(u8 *)e->p->doc + off, len};
    if (len <= CHUNK_MAX) { // a source line; the cap split is for nothing else
        MmNode *n = emit_one(e->p->e, s, e->type, e->join);
        if (n) n->aux = text_aux(e->p, e->type);
    } else {
        emit_capped(e->p->e, s, e->type, e->join);
    }
    e->join = MM_JOIN_NONE;
}

// Emit [ro, re) of the inline run's store as `type` nodes appended to `parent`, each a
// verbatim document slice. Only split-eligible types belong here -- ones whose
// content reconstructs by concatenating the pieces, so a seam-crossing range can
// become several nodes without changing meaning.
// Out of line: only the copy path reaches it, and keeping it out lets the
// zero-copy path below stay a couple of stores.
static void emit_slice_runs(Parser *p, isize ro, isize re, u8 type, u8 join) {
    ChunkCtx e = {p, type, join};
    seg_visit_runs(p->segs, p->nseg, ro, re, emit_chunk_cb, &e);
}

static MM_PARSER_HOT void emit_slice_as(Parser *p, isize ro, isize re, u8 type, u8 join) {
    if (re <= ro) return;
    if (!p->segs) { // zero-copy: inline run coordinates are already document offsets
        String s = {(u8 *)p->gd + ro, re - ro};
        if (s.len <= CHUNK_MAX) {
            MmNode *n = emit_one(p->e, s, type, join);
            if (n) n->aux = text_aux(p, type);
            return;
        }
        emit_capped(p->e, s, type, join); // over 64 KB: split, and no fact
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
        // Include the literal pipe in the following source slice.
        pos = pipe;
    }
    if (pos < end) emit_slice_as(p, pos, end, type, join);
}

// Inline fields use the same source-backed chunk shape as reference definitions
// when a joined-store slice crosses stripped container prefixes.
static void emit_inline_link_field(Parser *p, MmNodeType type, String s, int keep_empty) {
    if (!s.data) return;
    String source = p_doc(p, s);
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

// A literal image description is held by TEXT children cut like any inline
// text: one chunk per source line, each line end a MM_JOIN_NL on the chunk
// after it. The chunks are appended while the image node is open, so they are
// its children. Empty alt keeps no child, so `![](u)` still renders alt="".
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

// txt_start/txt_end (out, relative to `text`) bound the link-text bytes so the
// caller can inline-resolve them; 0/0 for an image whose alt stays literal.
// An image description is alt text. Markdown keeps it literal. CommonMark
// resolves it like link text, and the caller then flattens it to the text
// between the markup (flatten_alt); past NEST_DEPTH_MAX it stays literal.
static MmNode *parse_link_slice(Parser *p, String text, int *consumed, int *txt_start, int *txt_end,
                              int close_rel) {
    int i = 0;
    int is_image = 0;
    int literal_alt = !p->dl->link_cm || p->nest_depth >= NEST_DEPTH_MAX;
    *txt_start = 0;
    *txt_end = 0;
    if (text.len > 0 && text.data[0] == '!') {
        is_image = 1; i += 1;
    }
    i += 1; // consume '['
    int text_start = i;
    // The caller found the closing bracket on the token stream (link_close_match),
    // which is the only place nesting and code-span precedence are visible; -1
    // means there is none, so the '[' is literal.
    if (close_rel < text_start || close_rel >= text.len) return NULL;
    i = close_rel;
    if (text.data[i] != ']') return NULL;
    String link_text = str_slice(text, text_start, i - text_start);
    if (!is_image || !literal_alt) { *txt_start = text_start; *txt_end = i; } // [text_start, ']')
    i += 1; // consume ']'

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
            MmNode *link = node_create(p->e, is_image ? MM_NODE_IMAGE : MM_NODE_LINK);
            if (link) {
                // A link's text is resolved into children by the caller
                // (resolve_tokens), so no placeholder node is made here -- the
                // old flat TEXT child was overwritten on every link with
                // non-empty text. An image's alt becomes TEXT children instead.
                // The field children go first, before any of that content.
                link->level = collapsed ? MM_REF_COLLAPSED : MM_REF_FULL;
                emit_inline_link_fields(p, (String){0}, (String){0}, ref_id);
                if (is_image && literal_alt) set_image_alt(p, link_text);
                *consumed = j + 1;
                return link;
            }
        }
        return NULL; // "[text][..." without a closing inner ']': '[' is literal
    }

    if (i < text.len && text.data[i] == '(') {
        int k = i + 1;
        if (p->dl->link_cm)
            while (k < text.len && (text.data[k] == ' ' || text.data[k] == '\t' || text.data[k] == '\n')) k += 1;
        String url, title;
        if (scan_destination(text, k, 1, &url, &title, &k, p->dl)) {
            MmNode *link = node_create(p->e, is_image ? MM_NODE_IMAGE : MM_NODE_LINK);
            if (link) {
                // See the note in the reference branch above: field children
                // first, then the content children the caller resolves.
                emit_inline_link_fields(p, url, title, (String){0});
                if (is_image && literal_alt) set_image_alt(p, link_text);
                *consumed = k + 1;
                return link;
            }
        }
        if (!p->dl->link_cm) return NULL; // Markdown keeps the failed inline form literal
        // CommonMark retries the bracket as a shortcut reference, consuming
        // only [text] and leaving the failed parenthesis as following text.
    }

    // A shortcut's label cannot contain an unescaped bracket. In [[foo]] the
    // outer brackets therefore stay literal and the inner [foo] gets its own
    // chance to resolve. Markdown.pl 1.0.2b7 also rejects escaped brackets in
    // shortcuts; CommonMark permits them in labels. A literal Markdown image
    // description is exempt; a CommonMark one is a label like any other.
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

    // Shortcut reference "[text]": the renderer resolves it.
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

// Build the node for a resolved autolink: MM_NODE_LINK, with MM_REF_AUTOLINK_EMAIL on
// an email address so consumers prepend "mailto:" at output time (see the enum
// comment). Inline HTML does not come through here -- it is split-eligible, so
// the caller emits it as chunks via emit_slice_as.
static MmNode *angle_node(Parser *p, const u8 *D, u32 off, u32 len) {

    String inside = {(u8 *)D + off + 1, (isize)(len - 2)};
    int is_email = str_find_char(inside, '@') >= 0 && str_find_char(inside, ':') < 0;
    MmNode *link = node_create(p->e, MM_NODE_LINK);
    if (!link) return NULL;
    // url is always the bare input slice `inside` -- no arena copy, no
    // "mailto:" prefix built here. Every AST string must be a slice of the
    // caller's document bytes; a parse-arena-built "mailto:..." string would
    // violate that. Consumers that render this node (the html and fmt
    // renderers) add the prefix themselves when they see MM_REF_AUTOLINK_EMAIL, so
    // output is unchanged.
    String doc_inside = p_doc(p, inside);
    // Which spelling the source used, so the formatter can put it back. Both
    // values also mean "the url is on this node", not "look up a label".
    link->level = is_email ? MM_REF_AUTOLINK_EMAIL : MM_REF_AUTOLINK_URI;
    // The url child precedes the text child: field children lead.
    if (p->dl->table_cell) {
        emit_inline_link_field(p, MM_NODE_URL, inside, 0);
        emit_table_unescaped(p, off + 1, off + len - 1, MM_NODE_TEXT, MM_JOIN_NONE);
    } else {
        emit_link_fields(p->e, doc_inside, (String){0}, (String){0});
        node_create_text(p->e, doc_inside);
    }
    node_close(p->e, link); // close: the autolink's url and text children
    return link;
}


// Next '\n' at or after `s`, or `e`. The zero-copy path answers from the
// document's newline bitmap, which scan_nl_stop already built and the block pass
// is already hopping -- a ctz per line instead of a walk over the line's bytes.
// The copy path cannot: `D` is then the joined arena buffer and `s`/`e` are its
// coordinates, which `nl` does not index. That path already pays a memcpy and a
// second scan_inline, so a byte scan there is in the noise.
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

// One text range, as one chunk per source line. The '\n' leaves the slice and
// becomes structure -- a MM_JOIN_NL on the chunk that follows it -- so a consumer
// that has to act on soft line breaks reads them off the tree instead of
// rescanning the bytes, and the node array carries the line structure on its own
// with no side table to index.
//
// An empty piece is not a no-op here, because emit_slice drops an empty range and
// would take the join with it. A run ending exactly at a newline is routine -- it
// is what the seam flush in resolve_tokens produces at every prefix-stripped line
// boundary -- so the join gets a zero-length chunk of its own, the same shape a
// code span's blank interior line takes.
static void emit_text_lines(Parser *p, const u8 *D, isize ro, isize re) {
    BSTAT(text_runs, 1);
    // A leaf on one source line has nothing to cut, and resolve_segs already
    // established that for the whole leaf. Answering it here would re-scan the
    // run for every construct boundary it contains.
    if (!p->multiline) { BSTAT(text_single, 1); (void)D; emit_slice(p, ro, re, MM_JOIN_NONE); return; }
    // Batched emit. The node count is exact once the line ends are known -- one
    // per cut, plus the first piece when it is not empty -- so the whole run
    // comes from one arena reservation and one pass of plain stores instead of
    // an emit_slice call, with its store dispatch and bounds check, per line.
    //
    // Restricted to the zero-copy path, where a piece is a document slice, and
    // to runs no longer than CHUNK_MAX, which is what guarantees no piece needs
    // splitting. Anything else falls through to the general loop.
    if (!p->segs && p->nl && re - ro <= CHUNK_MAX) {
        // The line ends come from the newline bitmap because nothing else holds
        // them. The leaf's Seg array looks like the right source -- it is the
        // leaf's own structure, already in document coordinates -- but a Seg is a
        // contiguous *span*, not a line: the stop-map hop (see parse_doc) extends
        // one seg over a whole run of continuation lines on purpose, so a plain
        // two-line paragraph arrives here as nseg == 1. Cutting on segs was tried
        // and produces one node for the whole run, dropping every soft break
        // inside a span.
        //
        // bits_next before bits_count, not after: a run with no line end at all
        // is the whole of a one-line-per-paragraph document, and counting first
        // would charge it a popcount over the run to learn there was nothing to
        // do.
        //
        // Collecting the ends into a stack buffer during one forward walk, to
        // drop bits_count's second sweep, has now been measured twice and is
        // flat both times. A PC-sample profile of the parse phase on the curl
        // corpus says why: the sweep is 45 samples, and the walk that replaces
        // it grows from 27 to 54 to find the same ends one at a time. The three
        // queries together are ~100 samples against ~20 for the node stores, so
        // the queries are where this loop's cost is -- but not in the sweep
        // specifically, and not in a way that collecting removes.
        isize first = bits_next(p->nl, ro, re);
        BSTAT(text_first_repeat, first < re && first == p->first_nl);
        if (first >= re) { BSTAT(text_no_cut, 1); emit_slice(p, ro, re, MM_JOIN_NONE); return; }
        {
            Emit *e = p->e;
            isize cuts = bits_count(p->nl, ro, re);
            BSTAT(text_one_cut, cuts == 1);
            BSTAT(text_many_cuts, cuts > 1);
            BSTAT(text_cuts, cuts);
            BSTAT(text_cut_bytes, re - ro);
            isize count = cuts + (first > ro ? 1 : 0);
            MmNode *out = reserve_nodes(e, count);
            if (out) {
                isize at = 0;
                i32 index = (i32)e->n;
                // This is the path every soft-wrapped paragraph takes, so the
                // fact has to be stamped here too and not only in emit_one.
                i16 fact = text_aux(p, (u8)MM_NODE_TEXT);
                // Only the first piece can be omitted: if the run starts at a
                // newline there is no pre-break text. Every later piece needs a
                // node, even when empty, to carry its MM_JOIN_NL.
                if (first > ro) {
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NONE,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + ro) - e->doc),
                                         .text_len = (u16)(first - ro)};
                }
                if (cuts == 1) {
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NL,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + first + 1) - e->doc),
                                         .text_len = (u16)(re - first - 1)};
                    e->n += at;
                    return;
                }
                // Walk set bits from the current word instead of restarting
                // bits_next (mask, limit and word lookup) at every line end.
                isize i = first, word = first >> 6, word_end = (re + 63) >> 6;
                u64 pending = p->nl[word] & (~0ULL << (first & 63));
                for (;;) {
                    isize start = i + 1;
                    pending &= pending - 1;
                    while (!pending && ++word < word_end) pending = p->nl[word];
                    i = pending ? (word << 6) + __builtin_ctzll(pending) : re;
                    if (i > re) i = re;
                    // The zero-copy path's store is always the document itself.
                    out[at++] = (MmNode){.type = (u8)MM_NODE_TEXT, .level = MM_JOIN_NL,
                                         .aux = fact, .skip = ++index,
                                         .text_off = (u32)((p->gd + start) - e->doc),
                                         .text_len = (u16)(i - start)};
                    if (i >= re) break;
                }
                e->n += at;
                return;
            }
        }
    }
    // The general loop: the copy path, and any run past CHUNK_MAX.
    isize start = ro;
    u8 join = MM_JOIN_NONE;
    for (;;) {
        isize i = next_line_end(p, D, start, re);
        if (i >= re) break;
        if (i > start) emit_slice(p, start, i, join);
        else if (join != MM_JOIN_NONE) node_create_join(p->e, (String){0}, join);
        join = MM_JOIN_NL;
        start = i + 1;
    }
    if (re > start) emit_slice(p, start, re, join);
    else if (join != MM_JOIN_NONE) node_create_join(p->e, (String){0}, join);
}

// Markdown.pl's _DoHardBreaks (" {2,}\n" -> one retained space, <br />, then the
// rest starting at the '\n'), applied as a text run is emitted rather than as a
// post-pass over the finished paragraph. Emitting it here keeps node output
// strictly append-only — a post-pass has to splice two nodes into the middle of a
// finished sibling chain, which is cheap for pointers and expensive for an array.
// Gated by Parser.allow_break, which resolve_segs sets only when the paragraph's
// source range actually holds a "  \n", so the byte scan below never runs for an
// ordinary line.
//
// The tail deliberately still begins at the '\n': emit_text_lines then cuts it
// like any other line end, so the break byte reaches the consumer as structure
// without a second special case here. The
// backslash spelling in scan_inline leaves its '\n' the same way, and so needs no
// handling of its own either.
static inline __attribute__((always_inline)) void emit_text_run(Parser *p, const u8 *D, isize ro, isize re) {
    isize start = ro;
    if (p->allow_break) {
        for (isize i = start + 1; i < re; i += 1) {
            if (D[i] != '\n') continue;
            isize sp = 0;
            while (start + sp < i && D[i - 1 - sp] == ' ') sp += 1;
            if (sp < 2) continue;
            // Emit the head *before* allocating the break: nodes are appended
            // in preorder, so allocating br first would place it at a lower
            // index than the text it follows.
            emit_text_lines(p, D, start, i - sp + 1);
            MmNode *br = node_create(p->e, MM_NODE_HARD_BREAK);
            if (!br) break;
            start = i;  // the tail begins at the '\n' itself
            i = start;  // the loop's step resumes at start + 1
        }
    }
    emit_text_lines(p, D, start, re);
}

// Rich brace spans and link labels are ownership boundaries. Matching brackets
// skips complete brace spans; matching braces skips complete links, but a link
// label may not steal an unmatched '}' from its enclosing brace span. Code and
// angle tokens protect their bytes in either scan. Lookahead allocates no nodes.

static isize brace_close_match(Parser *p, const u8 *D, Token *tk, isize n,
                               isize i, isize end, u32 mask, int budget);

// Is there any '}' token after the '{' at token `i`, anywhere in the array?
// When not, no brace span can form from here on, whatever the caller's nesting
// budget, line cap or flags -- the one fact about a '{' that every lookahead
// can share. The walk records its answer on each '{' it passes, so the stretch
// between two '}' tokens is walked once.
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

// The closing bracket of the '[' at token `i` (or of the '[' after a TOK_BANG):
// the first unnested ']' before `end`, or n. Called with a Parser this applies
// the brace-span ownership rules above; with NULL, the plain rules documented
// at link_close_match.
//
// One scan settles every bracket it walks over, not just its own. The open
// brackets form a stack threaded through Token.match; each ']' pops one and
// records the pair, and whatever is left when the scan stops is recorded as
// unclosed up to that point. A later scan reads the answer, and steps over a
// recorded pair in one move. Without this every unclosed '[' rescans to the
// end of its line and nested brackets rescan each other.
//
// An answer is recorded only when it cannot depend on the caller: no brace
// token, escaped backtick, or span cut by `end` between the bracket and where
// its scan stopped. `tainted` is the highest stack entry that saw one; entries
// above it were opened later and are unaffected.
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
    int braced = 0;      // met a live '{' or '}': this scan's work is unrecorded
    isize top = base, tainted = -1;
    tk[base].match = 0;
    isize j = base + 1;
    for (; j < n && (isize)tk[j].off < end; j += 1) {
        Token t = tk[j];
        if (braced && p->brace_fuel) *p->brace_fuel -= 1;
        if (t.kind == (u8)TOK_CODE) {
            if (t.flags & TOKF_ESCAPED) {
                tainted = top;
                if (!plain) continue;
            }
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
        } else if (t.kind == (u8)TOK_CURLY_OPEN || t.kind == (u8)TOK_CURLY_CLOSE) {
            // A '{' with no '}' anywhere after it is inert for every caller,
            // and so is every brace once the leaf's allowance is spent.
            if (!plain && p->brace_fuel && *p->brace_fuel <= 0) continue;
            if (!plain && t.kind == (u8)TOK_CURLY_OPEN && !curly_close_ahead(p, tk, j)) continue;
            tainted = top;
            if (plain) continue;
            braced = 1;
            if (t.kind == (u8)TOK_CURLY_OPEN && budget > 0) {
                isize line_end = next_line_end(p, D, t.off, end);
                int saved_no_link = p->no_inner_link;
                p->no_inner_link = 1; // the brace would be inside this link's label
                isize c = brace_close_match(p, D, tk, n, j, line_end, mask, budget);
                p->no_inner_link = saved_no_link;
                if (c < n) j = c;
            } else if (t.kind == (u8)TOK_CURLY_CLOSE && in_brace) {
                break;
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
                    // Unclosed past `end`: so is everything it is nested in.
                    if (stop >= n || (isize)tk[stop].off >= end) { j = stop; goto unclosed; }
                    record = 0;
                }
                if (record) {
                    tk[j].match = (u32)(j - top);
                    top = j;
                    continue;
                }
                // The stored answer came from a wider scan than this one. Give
                // the stack up and count nesting the plain way.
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
                tk[base].match = base > tainted ? (u32)(j - base) : 0;
                return j;
            } else {
                isize parent = top - (isize)tk[top].match;
                tk[top].match = top > tainted ? (u32)(j - top) : 0;
                top = parent;
            }
        }
    }
    if (j < n && (isize)tk[j].off < end) tainted = top; // stopped at an owning '}'
unclosed:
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

static isize brace_link_close_match(Parser *p, const u8 *D, Token *tk, isize n,
                                    isize i, isize end, u32 mask, int budget, int in_brace) {
    return bracket_close(p, D, tk, n, i, end, mask, budget, in_brace);
}

// Probe the same suffix grammar as parse_link_slice, without constructing a
// link. A shortcut protects only its label; an explicit suffix also protects
// braces in the destination, title or reference label.
static isize brace_link_end(Parser *p, const u8 *D, Token *tk, isize i,
                            isize close, isize end) {
    isize a = (isize)tk[close].off + 1;
    isize after = a;
    while (after < end && D[after] == ' ') after += 1;
    if (after < end && D[after] == '[') {
        String label = {(u8 *)D + after + 1, end - after - 1};
        int c = ref_label_end(label, 0, p->dl);
        return c < label.len && label.data[c] == ']' ? after + c + 2 : -1;
    }
    if (a < end && D[a] == '(') {
        String body = {(u8 *)D + a + 1, end - a - 1};
        String url, title;
        int used = 0;
        return scan_destination(body, 0, 1, &url, &title, &used, p->dl) ? a + used + 2 : -1;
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
    isize cap = (isize)tk[i].off + CHUNK_MAX + 2;
    if (end > cap) end = cap;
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
        } else if ((mask & IM_LINK) && budget > 0 &&
                   (t.kind == (u8)TOK_BANG || (t.kind == (u8)TOK_LINK_OPEN && !p->no_inner_link))) {
            isize c = brace_link_close_match(p, D, tk, n, j, end, mask, budget - depth, 1);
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

// A rich span has one exact source slice, so it cannot cross a physical line
// or exceed the wire slice limit. Empty interiors retain their actual offset,
// including on the joined-copy path. Keep this cold work out of the resolver.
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
    isize cap = (isize)tk[i].off + CHUNK_MAX + 2;
    if (lend > cap) lend = cap;
    lend = next_line_end(p, D, tk[i].off, lend);
    isize j = brace_close_match(p, D, tk, n, i, lend, mask, NEST_DEPTH_MAX - p->nest_depth);
    if (j >= n) return 0;

    isize istart = (isize)tk[i].off + 1;   // the '{' token is 1 byte wide
    isize ilen = (isize)tk[j].off - istart;
    if (ilen > CHUNK_MAX) return 0;
    String s_doc = ilen ? p_doc(p, (String){(u8 *)D + istart, ilen})
                       : p_doc(p, (String){(u8 *)D + tk[i].off, 1});
    if (!ilen && s_doc.data) { s_doc.data += 1; s_doc.len = 0; }
    if (s_doc.len != ilen) return 0;       // empty span: both 0, still a node
    *close_tok = j;
    *inner = s_doc;
    return 1;
}

// Retype an emphasis placeholder as a text leaf, promoting its already-emitted
// children to following siblings. Preorder stays unchanged; only skip shrinks.
// len == 0 empties the outer placeholder consumed by a CommonMark strong pair.
static inline void emphasis_to_text(Parser *p, MmNode *node, u32 off, int len) {
    if (!node) return;
    node->type = MM_NODE_TEXT;
    node->level = MM_JOIN_NONE;
    String text = len ? p_doc(p, (String){(u8 *)p->gd + off, len}) : (String){0};
    node_set_text(p->e, node, text);
    node->skip = (i32)(node_index(p->arena, node) + 1);
}

// A CommonMark image description is alt text: keep only the text between the
// markup, as chunks plus reference boundaries whose definedness the consumer
// decides. Rewrites the image's resolved subtree in place;
// it is the last thing emitted, so the head shrinks by what was dropped.
// Emphasis wrappers, inline link/image nodes with their fields, and hard breaks
// go (the next chunk carries the line join). Code span and inline HTML chunks
// stay as LITERAL_TEXT: their bytes are not entity references.
static void flatten_alt_range(Emit *e, isize r, isize end, isize *write) {
    MmNode *nodes = (MmNode *)e->a->base;
    isize w = *write;
    isize literal_end = 0; // inside a code span's chunks until this index
    while (r < end) {
        MmNode nd = nodes[r];
        switch (nd.type) {
        case MM_NODE_LINK:
        case MM_NODE_IMAGE:
            if (mm_ref_needs_lookup(nd.level)) {
                // Reference definedness belongs to the consumer. Keep this
                // boundary and its fields, but flatten its description too.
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
        case MM_NODE_CODE_SPAN:
            literal_end = nd.skip;
            r += 1;
            break;
        case MM_NODE_URL:
        case MM_NODE_TITLE:
        case MM_NODE_LABEL:
            r = nd.skip; // a nested link's or image's fields
            break;
        default:
            r += 1; // a wrapper or break: drop the node, keep what it holds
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

// Re-tokenize only this label, in the parent's byte store and coordinate system.
// Its scratch frame starts after the live outer tokens, bitmap and joined view.
static int resolve_link_label(Parser *p, MmNode *link, InlineTokens parent,
                              isize start, isize end, u32 mask) {
    // Link text may contain images but not links. Without a ![ candidate,
    // brackets can stay plain text. A CommonMark image description may contain
    // links, unless the image itself sits in link text.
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
    }
    Arena *scratch = p->scratch;
    u8 *mark = scratch->ptr;
    Token *tokens = arena_alloc_array_nozero(scratch, end - start + 1, (isize)sizeof(Token));
    if (!tokens) return 0; // sticky OOM makes the whole parse fail
    String store = {(u8 *)parent.D, parent.dlen};
    isize count = scan_inline(store, start, end - start, parent.sp, tokens, 0, mask, p->dl, 0);
    child.tk_end = tokens + count;
    InlineTokens label = {parent.D, start, end, tokens, count, parent.dlen, parent.sp};
    resolve_tokens(&child, link, label, mask);
    scratch->ptr = mark;
    return !scratch->oom && !p->arena->oom;
}

// Resolve a inline run's token stream into inline children appended to `out`. `out` is
// the already-created block (paragraph, header, link) the children belong to, so
// nothing intermediate is allocated: the caller used to pass nothing and get back
// a throwaway MM_NODE_SPAN root whose children it immediately re-parented, which
// left one dead node per paragraph, header and link in the arena.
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
    // `off` is the opener's delimiter bytes. An opener still on this stack at
    // inline run end never found its closer (a later closer was consumed by a nested
    // pair): rewrite it into literal delimiter text with its children promoted
    // to siblings, matching CommonMark. See the unwind loop below.
    // `count` is the width this entry consumes (1 em / 2 strong). The rule of
    // three needs the original run's length modulo three, not this width; store
    // that remainder explicitly so runs over 255 cannot truncate it. `both`
    // records whether the original run could open and close.
    struct { MmNode *node; u8 ch; int count; u8 run_mod3; u8 both; u32 off; } open[EMPH_MAX];
    int depth = 0;
    // Under emph_runs_cm an opener run pushes one entry per delimiter (count ==
    // 1) instead of the Markdown split into a STRONG of 2 and an EMPH of 1,
    // which is what makes a run partially consumable and lets a leftover
    // delimiter keep its own offset.
    //
    // Read where it is used rather than hoisted to the top: every use is inside
    // the TOK_EMPH/TOK_STRONG case, and holding it live across the whole token
    // loop measured worse on prose -- 1/10 layouts, -1.3% AST on mobydick.md --
    // which is what a register lost in this function costs.
#define EMPH_RUNS (p->dl->emph_runs_cm)
    // '*' / '_': index of the nearest token after `i` that could close a run of
    // that character. `i` only grows, so each cursor only moves forward and the
    // lookahead costs one pass over the tokens in total, however many openers ask.
    isize closer[2] = {0, 0};
    // A negative probe covers nested ranges whose start was not skipped. A
    // positive probe also requires its complete witness inside the new range.
    LinkProbe inline_probe = {0}, ref_probe = {0};

    // Text is the bytes between tokens: `ts` is where the pending run starts,
    // and it ends wherever the next construct, escape or prefix gap begins.
    // A token that stays literal therefore does nothing.
    isize ts = g.start;
    // Cursor for the LINK_OPEN/BANG seam cap below: since `i` only increases
    // across this loop (every path advances it), the next SEAM token after `i`
    // only moves forward too — track it instead of rescanning from i+1 each time.
    isize seam = 0;
#define EMIT_TO(X) do { isize _x = (X); if (_x > ts) { emit_text_run(p, D, ts, _x); ts = _x; } } while (0)
    // Advance past token `i` and every token starting inside [tk[i].off, ENDOFF);
    // text resumes at ENDOFF. An angle span's body is lexed now (see the '<' arm
    // of scan_inline), so when the span wins those bytes its interior tokens
    // must not also be resolved.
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
            // The '\n' is content. A longer token also covers the next line's
            // container prefix or stripped indent, which is not: close the run
            // after the newline and resume past the prefix.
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
            // The backslash itself is not content: flush the run before it, emit
            // the break, and let the following '\n' start the next run the way
            // emit_text_run's two-space path leaves it.
            EMIT_TO(t.off);
            node_create(p->e, MM_NODE_HARD_BREAK);
            ts = (isize)t.off + 1;
            i += 1;
            break;
        }
        case TOK_CODE: {
            isize j = (t.flags & TOKF_ESCAPED) ? n : code_span_match(tk, n, i);
            if (j < n) {
                BSTAT(code_spans, 1);
                BSTAT(code_inner_tokens, j - i - 1);
                BSTAT(code_inner_specials, j - i - 1);
                EMIT_TO(t.off);
                isize cs = (isize)(t.off + t.len);
                isize ce = (isize)tk[j].off;
                String span = {(u8 *)D + cs, ce - cs};
                // A hard wrap inside a code span is presentation, not content:
                // each seam '\n' renders as a single space (CommonMark). That is
                // carried by MM_JOIN_SPACE on the following chunk instead of by
                // rewriting the bytes into a scratch buffer, so every chunk stays
                // a verbatim slice and needs no copy to point at.
                //
                // The strip rule ("one leading and one trailing space go, if
                // both are present") is defined on the normalized text, but a
                // '\n' normalizes to ' ', so testing either byte here gives the
                // same answer without materializing the normalized string.
                int sp0 = span.len >= 2 && (span.data[0] == ' ' || span.data[0] == '\n');
                int sp1 = span.len >= 2 && (span.data[span.len - 1] == ' ' ||
                                            span.data[span.len - 1] == '\n');
                // ...and, in CommonMark, not when the content is nothing but
                // spaces -- the rule's own exception: `` `  ` `` is two spaces
                // of content, not one stripped from each end leaving nothing
                // (#334). Markdown.pl's _DoCodeSpans trims both ends
                // unconditionally, so the default dialect is right to empty it.
                if (sp0 && sp1 && p->dl->code_span_all_sp) {
                    isize q = 0;
                    while (q < span.len && (span.data[q] == ' ' || span.data[q] == '\n')) q += 1;
                    if (q >= span.len) sp0 = sp1 = 0;
                }
                if (sp0 && sp1) span = str_slice(span, 1, span.len - 2);
                MmNode *cspan = node_create(p->e, MM_NODE_CODE_SPAN);
                if (cspan) {
                    // Content lives in TEXT children, same shape as
                    // MM_NODE_CODE_BLOCK. Split at every seam: each chunk then lies
                    // strictly inside one source line, so even on the inline run-copy
                    // path it maps back to exactly one document range. An empty
                    // span keeps no child, still rendering as <code></code>.
                    isize sbase = span.data - (const u8 *)D;
                    isize chunk_start = 0;
                    u8 join = MM_JOIN_NONE;
                    // A leaf on one source line holds no seam; otherwise the
                    // line ends come off the newline bitmap, not a byte walk.
                    for (isize b = 0; b <= span.len; b += 1) {
                        b = p->multiline ? next_line_end(p, D, sbase + b, sbase + span.len) - sbase : span.len;
                        if (b > chunk_start) {
                            if (p->dl->table_cell)
                                emit_table_unescaped(p, sbase + chunk_start, sbase + b, MM_NODE_TEXT, join);
                            else
                                emit_slice(p, sbase + chunk_start, sbase + b, join);
                        } else if (join != MM_JOIN_NONE) {
                            // Empty piece between two seams: the join is the content.
                            node_create_join(p->e, (String){0}, join);
                        }
                        chunk_start = b + 1;
                        join = MM_JOIN_SPACE;
                    }
                    node_close(p->e, cspan); // close: chunk children done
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
                emit_slice_as(p, t.off, t.off + t.len, (u8)MM_NODE_HTML_INLINE, MM_JOIN_NONE);
            }
            SKIP_COVERED(t.off + t.len);
            break;
        }
        case TOK_ANGLE_OPEN: {
            // A '<' lex could not close within its line: retry the scan over
            // the whole inline run (the joined lines), where a multi-line tag or
            // autolink can complete — same view production's inline run re-lex had.
            u8 akind = 0;
            isize alen = scan_angle(D, t.off, g.end, &akind, p->dl->angle_cm);
            if (alen > 0) {
                EMIT_TO(t.off);
                // Inline HTML is split-eligible (sibling chunks); an autolink is
                // a single node built by angle_node.
                if (akind == (u8)TOK_HTML_INLINE) {
                    emit_slice_as(p, t.off, t.off + alen, (u8)MM_NODE_HTML_INLINE, MM_JOIN_NONE);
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
            // In a zero-copy inline run the link must resolve within its line (the
            // pre-scan guaranteed completion); cap the slice at the next seam
            // so the byte scan cannot walk into the next line's prefix.
            // Copied runs carry no seam tokens: the cap stays g.end.
            // `seam` only advances: re-advance past any seam index the cursor
            // already passed relative to a smaller i (seam <= i), then it's
            // either n or the first SEAM token strictly after i.
            while (seam < n && (seam <= i || !(tk[seam].flags & TOKF_SEAM))) seam += 1;
            isize lend = seam < n ? (isize)tk[seam].off : g.end;
            String sub = {(u8 *)D + t.off, lend - t.off};
            int consumed = 0, txt_s = 0, txt_e = 0;
            // Flush before parsing, not after: parse_link_slice allocates the
            // link node up front, so a pending text run flushed afterwards would
            // land at a HIGHER index than the link it precedes as a sibling --
            // fine for pointers, but it breaks the preorder the node array (and
            // therefore skip) depends on. Flushing here costs an extra TEXT node
            // only when the link parse then fails, and adjacent TEXT nodes are
            // concatenation-equivalent everywhere.
            EMIT_TO(t.off);
            isize close_tok = (mask & IM_CURLY)
                ? brace_link_close_match(p, D, tk, n, i, lend, mask, NEST_DEPTH_MAX - p->nest_depth, 0)
                : link_close_match(tk, n, i, lend);
            if (t.kind == (u8)TOK_LINK_OPEN && close_tok < n) {
                // A plain text label is just OPEN, TEXT, CLOSE: it cannot
                // contain an inner [text][label], so avoid the suffix probe on
                // the common path (especially for default-dialect links).
                if ((p->dl->link_cm && has_inner_link(D, tk, n, i, close_tok, p->dl, 0, &inline_probe)) ||
                    (close_tok > i + 2 && ref_suffix_end(D, (isize)tk[close_tok].off + 1, lend, p->dl) &&
                     has_inner_link(D, tk, n, i, close_tok, p->dl, 1, &ref_probe))) {
                    i += 1;
                    break;
                }
            }
            int close_rel = close_tok < n ? (int)(tk[close_tok].off - t.off) : -1;
            MmNode *link = parse_link_slice(p, sub, &consumed, &txt_s, &txt_e, close_rel);
            if (link) {
                // Link text is inline content: resolve it into the link's
                // children (emphasis, code, inline HTML) rather than the flat
                // text node parse_link_slice left. Links can't nest, so re-lex
                // the [...] byte range with IM_LINK cleared — '[' etc. inside
                // become literal text (no wasted link-parse attempt), and the
                // reduced token stream resolves like any other span. (A literal
                // image description reports txt_e == txt_s.)
                if (txt_e > txt_s) {
                    isize a_off = (isize)(t.off + (u32)txt_s);
                    isize b_off = (isize)(t.off + (u32)txt_e);
                    BSTAT(link_labels, 1);
                    // The outer scan already tokenized the label. With no
                    // token between the brackets it holds no escape, seam or
                    // construct, so the nested scan with IM_LINK cleared would
                    // produce the same text. An image has an extra '[' token
                    // after '!'.
                    isize label_tok = i + (t.kind == (u8)TOK_BANG ? 2 : 1);
                    if (close_tok == label_tok) {
                        // Use the same emitter as the nested resolver: it still
                        // cuts soft wraps and maps copied inline run seams to source.
                        BSTAT(link_plain, 1);
                        BSTAT(link_plain_bytes, b_off - a_off);
                        emit_text_run(p, D, a_off, b_off);
                    } else {
                        if (!resolve_link_label(p, link, g, a_off, b_off, mask)) return;
                    }
                }
                node_close(p->e, link); // close: link text resolved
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
            // Search down for the opener to pair with, rather than testing only
            // the top of the stack. Two reasons, both of them bugs the top-only
            // test caused (and both independent of the flanking model at the lex
            // site, so neither disturbs the intraword/punctuation dialect):
            //
            //   - A closer may reach *past* an opener of a different delimiter,
            //     which is then discarded: once a pair matches, delimiters between
            //     them can never match. Top-only left the inner opener live, so
            //     `*foo _bar* baz_` paired the '_'s across the '*' span instead of
            //     leaving them literal.
            //   - Rule of 3: when either run can both open and close, runs whose
            //     combined length divides by 3 do not pair unless both do. This is
            //     what stops the `**` in `*foo**bar**baz*` from closing the outer
            //     `*` (1 + 2 == 3) instead of opening a strong. A rejected opener
            //     is skipped, not fatal -- the search continues further down.
            int match = -1;
            if (t.flags & TOKF_CAN_CLOSE) {
                for (int k = depth - 1; k >= 0; k -= 1) {
                    // The width test is Markdown's: a 2-wide STRONG entry cannot
                    // be closed by a single delimiter there. It needs no dialect
                    // test -- under emph_runs_cm every entry is one delimiter
                    // wide and every closer at least one, so it is already
                    // vacuous, and the loop stays exactly what it was.
                    if (open[k].ch != c || open[k].count > count) continue;
                    if ((both || open[k].both) &&
                        (open[k].run_mod3 + count) % 3 == 0 &&
                        !(open[k].run_mod3 == 0 && count % 3 == 0)) continue;
                    match = k;
                    break;
                }
            }
            int cclose = match >= 0;
            // A word-internal closer (followed by a word char) may only close an
            // opener within the same word: whitespace between the opener and
            // this run means they're in different words, so it isn't a valid
            // close (symmetric to the WORD_OPEN bound). It falls through to the
            // opener path, where its own WORD_OPEN bound applies.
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
                // Lookahead before opening (mirrors TOK_CODE): a same-char
                // CAN_CLOSE token must exist ahead, else the run is literal.
                // A found closer may still be consumed by a code span / link,
                // leaving the node open to inline run end (accepted residue).
                int wm = c == '_';
                isize j = closer[wm];
                while (j < n && (j <= i ||
                       !((tk[j].kind == (u8)TOK_EMPH || tk[j].kind == (u8)TOK_STRONG) &&
                         (tk[j].flags & TOKF_CAN_CLOSE) && D[tk[j].off] == c))) j += 1;
                closer[wm] = j;
                if (j >= n) {
                    copen = 0;
                } else if (t.flags & TOKF_WORD_OPEN) {
                    // A word-internal opener (emphasis begun mid-word) may only
                    // close within that same word: no whitespace before the
                    // nearest candidate. The candidate is usually the next
                    // token, where the word's end can be far.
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
                // Openers above the match are now unmatchable: rewrite each into
                // its literal delimiter text. Innermost first, the same order and
                // the same splice as the inline run-end unwind below.
                while (depth - 1 > match) {
                    depth -= 1;
                    emphasis_to_text(p, open[depth].node, open[depth].off, open[depth].count);
                }
                int remaining = count;
                int was_depth = depth;
                if (EMPH_RUNS) {
                    // CommonMark takes two delimiters at a time, but only from
                    // *one* opener run: `min(2, closer_left, opener_run_left)`,
                    // then it searches again, possibly landing on a different
                    // run. Pairing across two runs is what would turn
                    // `*foo *bar**` into a strong (#409) and invert `**foo
                    // *bar***` (#431). Two stack entries belong to the same run
                    // when their offsets are adjacent -- each delimiter was
                    // pushed with its own.
                    //
                    // A pair retypes the inner placeholder to STRONG and marks
                    // the outer to be emptied; a lone delimiter keeps its
                    // placeholder as the EMPH it was created as.
                    while (remaining > 0 && depth > 0 && open[depth - 1].ch == c) {
                        int run = 1;
                        while (depth - run - 1 >= 0 && open[depth - run - 1].ch == c &&
                               open[depth - run].off == open[depth - run - 1].off + 1) run += 1;
                        if (remaining >= 2 && run >= 2) {
                            MmNode *inner = open[depth - 1].node;
                            if (inner) inner->type = (u8)MM_NODE_STRONG;
                            // count == 0 marks the pair's outer entry for the
                            // close loop below. Marking in the entry rather than
                            // collecting indices keeps resolve_tokens' stack
                            // frame the size it was -- this is the hottest
                            // function in the parser. A consumed entry never
                            // becomes unmatched literal text, so its count is free.
                            open[depth - 2].count = 0;
                            remaining -= 2;
                            depth -= 2;
                        } else {
                            remaining -= 1;
                            depth -= 1;
                        }
                    }
                    // Each arm unwinds its own: the emptying test below belongs
                    // to this one alone, and a shared loop carrying it measured
                    // against the default dialect for no reason -- the entries
                    // there are 1 or 2 wide and never 0.
                    //
                    // After the close, not before: node_close sets a node's skip
                    // to span its children, which would undo the leaf splice and
                    // leave an empty TEXT node swallowing the content it was
                    // meant to release.
                    while (was_depth > depth) { // close: matched closer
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
                    while (was_depth > depth) { // close: matched closer
                        was_depth -= 1;
                        node_close(p->e, open[was_depth].node);
                    }
                }
                ts = (isize)t.off + (count - remaining); // leftover delimiters are text
                i += 1;
            } else if (copen && !EMPH_RUNS && count <= 3 && depth + 2 <= EMPH_MAX) {
                EMIT_TO(t.off);
                ts = (isize)t.off + count;
                // Both entries of a split run carry the *run's* length, not their
                // own width: the rule-of-3 test above is defined on runs.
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
                // Second, not first: the Markdown branch above is the hot one,
                // and reaching this test at all means that branch declined --
                // in the default dialect only for a run longer than 3.
                EMIT_TO(t.off);
                // One placeholder node per delimiter, outermost first, all EMPH
                // until a closer decides otherwise. Two properties come out of
                // this: the run can be consumed a piece at a time, and a piece
                // that is never consumed becomes literal text at its *own*
                // offset (emphasis_to_text), which is what puts the leftover '*'
                // of `**foo*` before the emphasis rather than inside it.
                int room = EMPH_MAX - depth;
                int push = count <= room ? count : room;
                // A run past the stack's depth keeps its leading delimiters as
                // text: consumption works from the inner end, so those are the
                // ones that would have gone literal anyway.
                // literal excess precedes, not nests inside, placeholders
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
                i += 1;   // opened nothing: the '{' is text
            }
            break;
        }
        default: i += 1; break; // ')(', '}', ']': literal
        }
    }
    EMIT_TO(g.end);
    // Unwrap unmatched openers innermost first. Retyping each placeholder as a
    // leaf promotes its following preorder descendants; no nodes are moved.
    while (depth > 0) {
        depth -= 1;
        emphasis_to_text(p, open[depth].node, open[depth].off, open[depth].count);
    }
#undef EMIT_TO
#undef SKIP_COVERED
#undef EMPH_RUNS
}


// -----------------------------------------------------------------------------
// Container stack (blockquotes, lists, list items).
// -----------------------------------------------------------------------------
enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 32 };

typedef struct {
    u8 kind;
    u8 blank_pending;
    u8 partial_indent; // C_ITEM: minimum 1-3-space continuation; 4 disables it
    u8 indent;         // C_ITEM, CM only: exact logical continuation indentation
    u8 empty_blank_break; // CM empty item: unindented blank forbids continuation
    MmNode *node;   // no tail cursor: children land by preorder append
} Container;

// A raw byte offset plus its visual column. A partial tab keeps off on the tab
// while its remaining virtual spaces are consumed, just like cmark's cursor.
typedef struct { isize off; isize column; u8 partial_tab; } IndentCursor;

static __attribute__((noinline)) void cm_cursor_bytes(
        IndentCursor *c, const u8 *d, isize e, isize n) {
    while (n-- > 0 && c->off < e) {
        if (c->partial_tab) { c->column += c->partial_tab; c->partial_tab = 0; c->off += 1; continue; }
        c->column += d[c->off] == '\t' ? 4 - (c->column & 3) : 1;
        c->off += 1;
    }
}

// Consume exactly n logical whitespace columns. A tab may be left at off.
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
    for (int indent = 0; indent <= 3; indent += 1) {
        if (!q.partial_tab && q.off < e && d[q.off] == '>') goto marker;
        if (indent == 3 || !cm_cursor_columns(&q, d, e, 1)) return 0;
    }
    return 0;

marker:
    q.off += 1;
    q.column += 1;
    if (q.off < e && (d[q.off] == ' ' || d[q.off] == '\t'))
        (void)cm_cursor_columns(&q, d, e, 1);
    *c = q;
    return 1;
}

static inline int scan_quote_cm(IndentCursor *c, const u8 *d, isize e) {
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
    // Original Markdown: the marker is '>' plus one optional space
    // (Markdown.pl strips /^[ ]*>[ ]?/); further spaces are content.
    if (i < s.len && s.data[i] == ' ') i += 1;
    return i - off;
}

// Blockquote levels among stk[0, k). A blank line closes a blockquote but not a
// list item, so "did this line drop a quote marker" is the test that decides
// whether a raw block spanning blanks survives it: a fence under a list item
// keeps its interior blanks, the same fence under a lost `>` closes (#128).
static int quote_count(const Container *stk, int k) {
    int q = 0;
    for (int i = 0; i < k; i += 1) q += stk[i].kind == C_QUOTE;
    return q;
}

// Match the open containers' line prefixes against a raw line; returns how many
// levels matched and sets *off past the consumed prefix bytes.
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
    isize count, len, breakout, index;
} CmRefCache;

static CmRefField cm_ref_locate(const CmRefLine *lines, isize count,
                                const u8 *view, String field) {
    if (!field.data) return (CmRefField){0};
    isize s = (isize)(field.data - view);
    return (CmRefField){cm_ref_source_offset(lines, count, s),
                        cm_ref_source_offset(lines, count, s + field.len), 1};
}

// Reconstruct just a plausible definition's logical lines, stripping matched
// container prefixes. A prefix-less continuation is kept: CM can consume a
// definition's destination lazily across the edge of a quote or list item.
// The view and line map are scratch-only; map the three fields back to source
// offsets before FLUSH_PARA reuses that scratch region.
static int scan_ref_def_contained_cached(String doc, isize start, isize first_off, const u64 *nl,
                                  const Container *stk, int depth, Arena *scratch,
                                  const ParseRules *dl, CmRefLocated *result, CmRefCache *cache) {
    if (cache->view) goto cached;
    // Most definitions fit on one line. They need only the following logical
    // line to rule out a possible title; reconstructing the whole paragraph for
    // each such definition makes consecutive definitions quadratic.
    isize first_end = bits_next(nl, start, doc.len);
    isize next = first_end < doc.len ? first_end + 1 : doc.len;
    int next_may_be_title = 0;
    if (next < doc.len) {
        isize le = bits_next(nl, next, doc.len);
        String line = {(u8 *)doc.data + next, le - next};
        IndentCursor cur = {0};
        int matched = match_prefix_cm(stk, depth, line, &cur);
        isize off = matched == depth ? cur.off : 0;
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
        isize le = bits_next(nl, q, n);
        String line = {(u8 *)doc.data + q, le - q};
        IndentCursor cur = {0};
        int matched = match_prefix_cm(stk, depth, line, &cur);
        isize off = q == start ? first_off : matched == depth ? cur.off : 0;
        if (is_blank((String){line.data + off, line.len - off})) break;
        count += 1;
        q = le < n ? le + 1 : n;
    }
    if (!count) return 0;
    u8 *mark = scratch->ptr;
    u8 *view = arena_alloc_nozero(scratch, q - start);
    CmRefLine *lines = arena_alloc_array_nozero(scratch, count, sizeof(CmRefLine));
    if (!view || !lines) {
        // A valid definition must not silently turn into literal prose just
        // because the transient mapping did not fit. mm_parse reports OOM.
        scratch->ptr = mark;
        scratch->oom = 1;
        return 0;
    }
    isize p = start, v = 0, breakout = -1;
    for (isize k = 0; k < count; k += 1) {
        isize le = bits_next(nl, p, n);
        String line = {(u8 *)doc.data + p, le - p};
        IndentCursor cur = {0};
        int matched = match_prefix_cm(stk, depth, line, &cur);
        isize off = p == start ? first_off : matched == depth ? cur.off : 0;
        if (p != start && matched < depth && breakout < 0) {
            isize lead = 0;
            while (lead < line.len && lead < 4 && line.data[lead] == ' ') lead += 1;
            if (lead < line.len && (line.data[lead] == '>' || line.data[lead] == '#' ||
                                    line.data[lead] == '-' || line.data[lead] == '*' ||
                                    line.data[lead] == '+')) breakout = v;
        }
        isize len = line.len - off;
        lines[k] = (CmRefLine){v, p + off, len, le < n ? le + 1 : n};
        mem_copy(view + v, line.data + off, len);
        v += len;
        if (le < n) view[v++] = '\n';
        p = le < n ? le + 1 : n;
    }
    *cache = (CmRefCache){view, lines, count, v, breakout, 0};

cached:;
    // The group advances by physical lines, so the cursor only moves forward.
    while (cache->index < cache->count && cache->lines[cache->index].next <= start)
        cache->index += 1;
    if (cache->index >= cache->count) return 0;
    CmRefLine line = cache->lines[cache->index];
    isize at = line.view + start + first_off - line.off;
    CmRefDef cached_ref;
    if (at < line.view || at > line.view + line.len ||
        !scan_ref_def_cm((String){cache->view, cache->len}, at, &cached_ref, dl) ||
        (cache->breakout >= at && cached_ref.end > cache->breakout)) return 0;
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

static int scan_ref_def_contained(String doc, isize start, isize first_off, const u64 *nl,
                                  const Container *stk, int depth, Arena *scratch,
                                  const ParseRules *dl, CmRefLocated *result) {
    u8 *mark = scratch->ptr;
    CmRefCache cache = {0};
    int ok = scan_ref_def_contained_cached(doc, start, first_off, nl, stk, depth, scratch, dl, result, &cache);
    scratch->ptr = mark;
    return ok;
}

static void emit_ref_field_located(Emit *e, MmNodeType type, CmRefField field,
                                   String doc, const u64 *nl,
                                   const Container *stk, int depth) {
    if (!field.present || (field.start == field.end && type != MM_NODE_TITLE)) return;
    if (field.start == field.end ||
        bits_next(nl, field.start, doc.len) >= field.end) {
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
        isize le = bits_next(nl, p, doc.len);
        isize hi = le < field.end ? le : field.end;
        emit_capped(e, (String){(u8 *)doc.data + p, hi - p}, MM_NODE_TEXT, join);
        if (le >= field.end) break;
        p = le + 1;
        String line = {(u8 *)doc.data + p, bits_next(nl, p, doc.len) - p};
        IndentCursor cur = {0};
        if (match_prefix_cm(stk, depth, line, &cur) == depth) p += cur.off;
        join = MM_JOIN_NL;
        if (p > field.end) break;
    }
    node_close(e, parent);
}

// Give both CommonMark scanners the same source-coordinate result. Root fields
// already slice the source; contained fields need the scratch view's line map.
static inline CmRefField cm_ref_source_field(String doc, String field) {
    if (!field.data) return (CmRefField){0};
    isize start = (isize)(field.data - doc.data);
    return (CmRefField){start, start + field.len, 1};
}

static __attribute__((noinline)) int scan_ref_def_located(String doc, isize start, isize first_off,
                                     const u64 *nl, const Container *stk, int depth,
                                     Arena *scratch, const ParseRules *dl, CmRefLocated *out) {
    if (depth) return scan_ref_def_contained(doc, start, first_off, nl, stk, depth, scratch, dl, out);
    CmRefDef ref;
    if (!scan_ref_def_cm(doc, start, &ref, dl)) return 0;
    *out = (CmRefLocated){cm_ref_source_field(doc, ref.id),
                         cm_ref_source_field(doc, ref.url),
                         cm_ref_source_field(doc, ref.title), ref.end};
    return 1;
}

static void emit_ref_def_located(Emit *e, CmRefLocated ref, String doc,
                                 const u64 *nl, const Container *stk, int depth) {
    MmNode *def = node_create(e, MM_NODE_REF_DEF);
    if (!def) return;
    emit_ref_field_located(e, MM_NODE_URL, ref.url, doc, nl, stk, depth);
    emit_ref_field_located(e, MM_NODE_TITLE, ref.title, doc, nl, stk, depth);
    emit_ref_field_located(e, MM_NODE_LABEL, ref.id, doc, nl, stk, depth);
    node_close(e, def);
}


static void cont_pop(Emit *e, Container *stk, int *depth) {
    Arena *a = e->a;
    Container *c = &stk[--*depth];
    node_close(e, c->node); // close: container's block children done
    if (c->kind == C_LIST) {
        // Denormalize the list's looseness onto its items. Every item has been
        // popped by now, so their skips are final and stepping by skip walks
        // exactly the item list.
        MmNode *base = (MmNode *)a->base;
        isize li = node_index(a, c->node);
        i16 loose = (i16)(c->node->aux & MM_AUX_LOOSE);
        for (isize it = li + 1; it < c->node->skip; it = base[it].skip) {
            base[it].aux = (i16)((base[it].aux & ~MM_AUX_LOOSE) | loose);
        }
    }
}

// A blank is not assigned to a list until the next nonblank line says which
// item's content (or sibling) survives it. The deepest eligible list wins:
// trailing blanks in a nested list then loosen the outer list when content
// resumes there, without making the nested list loose.
static void list_resolve_blank(Emit *e, Container *stk, int depth, int matched, int sibling) {
    int owner = -1;
    for (int k = depth - 1; k >= 0; k -= 1) {
        if (stk[k].kind != C_LIST || !stk[k].blank_pending) continue;
        if (owner < 0 && (matched > k + 1 || (matched == k + 1 && sibling))) owner = k;
    }
    for (int k = 0; k < depth; k += 1)
        if (stk[k].kind == C_LIST) stk[k].blank_pending = 0;
    // A marker-only item may have an indented blank before its first block.
    // Reference definitions are invisible too: a blank after the only def in
    // an item still separates no rendered blocks.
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

// ----------------------------------------------------------------------------
// SIMD scan substrate + block/inline driver.
// ----------------------------------------------------------------------------
#if defined(__aarch64__) || defined(__wasm_simd128__)
// Nibble-pair special LUTs: byte c is special iff lo_lut[lo(c)] & hi_lut[hi(c)].
// Encodes the 12-byte g_special set above (one bit per high-nibble group:
// hi 0x2->1, 0x3->2, 0x5->4, 0x6->8, 0x7->16). Both the NEON (vqtbl1q_u8) and
// wasm (wasm_i8x16_swizzle) classifiers index these tables; kept in sync with
// the scalar g_special by the consistency test in test.c.
static const u8 g_lo_lut[16] = {
    0x08, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x01, 0x01, 0x14, 0x06, 0x14, 0x00, 0x04,
};
static const u8 g_hi_lut[16] = {
    0x00, 0x00, 0x01, 0x02, 0x00, 0x04, 0x08, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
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

typedef struct { u64 *nl; u64 *stop; u64 *sp; u64 *wsnl; isize words; } NlStop;

// ' ' and 0x09..0x0D as one shift rather than a compare chain. This is the set
// CommonMark strips before a soft break and the set a Markdown.pl hard break is
// spelled from, and it is tested once per newline in the scan below, so the
// chain's extra compares showed up as scan throughput on line-dense input.
#define WS_SET ((1ULL << '\t') | (1ULL << '\n') | (1ULL << '\v') | (1ULL << '\f') \
                | (1ULL << '\r') | (1ULL << ' '))
static inline b32 is_line_ws(u8 c) { return c < 64 && ((WS_SET >> c) & 1); }

// Two per-newline bits for a 64-byte block, both derived from the same ctz walk
// over nlw because each wants the bytes around a newline and the block is in L1
// exactly once:
//
//   stop — the next byte does NOT begin a lowercase letter, so a run of such
//          lines is provably paragraph continuation and the inline run fast-path hops
//          over it.
//   wsnl — the newline is preceded by whitespace. Two questions hang off this
//          one bit, and neither wants it narrower:
//
//          A Markdown.pl hard break is "  \n", so every hard break is here --
//          as are line ends with one trailing space, which are not breaks. The
//          bit is therefore a gate and not an answer: see range_has_hard_break,
//          which settles the difference without a second bitmap. Gating
//          emit_text_run's byte scan on this bit alone was measured at 47% of
//          parse on hard-wrapped prose, because a false positive costs a whole
//          paragraph's scan rather than one line's -- one stray trailing space
//          in a 50-line paragraph opens the gate for all of it.
//
//          CommonMark's soft-break strip removes exactly this whitespace, so a
//          leaf with none of these bits needs no per-line processing at all on
//          the CM output path: with nothing to strip, a '\n' is an ordinary byte
//          the escaper copies through. That is what MM_TEXT_NO_WS_NL records.
//
//          Near-empty in real documents (0% of line ends in seven of the ten df
//          corpus files, 1-3% in the rest), which is what makes both gates
//          cheap: one bits_next over the range instead of walking its newlines
//          and loading the byte before each.
//
//          CommonMark's other hard-break spelling, a backslash at the line
//          ending, is deliberately NOT here. Its parity depends on the escape
//          structure, which only the tokenizer knows -- see the '\\' arm of
//          scan_inline -- so it needs neither this bit nor a scan.
//
// Pure scalar; shared by the NEON and wasm classify loops so they cannot diverge.
static inline u64 stop_bits(const u8 *d, isize j, isize n, u64 nlw, u64 *wsw) {
    u64 sw = 0, ww = 0, m = nlw;
    while (m) {
        isize b = __builtin_ctzll(m);
        m &= m - 1;
        isize i = j + b;
        u8 c = (i + 1 < n) ? (u8)(d[i + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) sw |= 1ULL << b;
        if (i >= 1 && is_line_ws(d[i - 1])) ww |= 1ULL << b;
    }
    *wsw = ww;
    return sw;
}

static NlStop scan_nl_stop(String input, Arena *a) {
    NlStop r = {0};
    isize n = input.len;
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    r.nl = arena_alloc_tail_array_nozero(a, words, sizeof(u64));
    r.stop = arena_alloc_tail_array_nozero(a, words, sizeof(u64));
    r.sp = arena_alloc_tail_array_nozero(a, words, sizeof(u64));
    r.wsnl = arena_alloc_tail_array_nozero(a, words, sizeof(u64));
    if (!r.nl || !r.stop || !r.sp || !r.wsnl) { r.nl = NULL; return r; }
    r.words = words;
    const u8 *d = input.data;
#if defined(__aarch64__) || defined(__wasm_simd128__)
    // SIMD overwrites every complete word; only the scalar tail needs zeroes.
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
#if defined(__aarch64__)
    uint8x16_t nlc = vdupq_n_u8('\n');
    uint8x16_t lo_lut = vld1q_u8(g_lo_lut), hi_lut = vld1q_u8(g_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F);
    for (; j + 64 <= n; j += 64) {
        uint8x16_t a0 = vld1q_u8(d + j);
        uint8x16_t a1 = vld1q_u8(d + j + 16);
        uint8x16_t a2 = vld1q_u8(d + j + 32);
        uint8x16_t a3 = vld1q_u8(d + j + 48);
        u64 nlw = bits64(
            vceqq_u8(a0, nlc), vceqq_u8(a1, nlc),
            vceqq_u8(a2, nlc), vceqq_u8(a3, nlc)
        );
        r.nl[j >> 6] = nlw;
        uint8x16_t l0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib)), h0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
        uint8x16_t l1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib)), h1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
        uint8x16_t l2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib)), h2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
        uint8x16_t l3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib)), h3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));
        r.sp[j >> 6] = bits64(vtstq_u8(l0, h0), vtstq_u8(l1, h1),
                                  vtstq_u8(l2, h2), vtstq_u8(l3, h3));
        r.stop[j >> 6] = stop_bits(d, j, n, nlw, &r.wsnl[j >> 6]);
    }
#elif defined(__wasm_simd128__)
    v128_t nlc = wasm_i8x16_splat('\n');
    v128_t lo_lut = wasm_v128_load(g_lo_lut), hi_lut = wasm_v128_load(g_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    for (; j + 64 <= n; j += 64) {
        v128_t a0 = wasm_v128_load(d + j), a1 = wasm_v128_load(d + j + 16);
        v128_t a2 = wasm_v128_load(d + j + 32), a3 = wasm_v128_load(d + j + 48);
        u64 nlw = wasm_bits64(
            wasm_i8x16_eq(a0, nlc), wasm_i8x16_eq(a1, nlc),
            wasm_i8x16_eq(a2, nlc), wasm_i8x16_eq(a3, nlc));
        r.nl[j >> 6] = nlw;
        v128_t l0 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a0, nib)), h0 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a0, 4));
        v128_t l1 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a1, nib)), h1 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a1, 4));
        v128_t l2 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a2, nib)), h2 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a2, 4));
        v128_t l3 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a3, nib)), h3 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a3, 4));
        r.sp[j >> 6] = wasm_bits64(
            wasm_i8x16_ne(wasm_v128_and(l0, h0), zero), wasm_i8x16_ne(wasm_v128_and(l1, h1), zero),
            wasm_i8x16_ne(wasm_v128_and(l2, h2), zero), wasm_i8x16_ne(wasm_v128_and(l3, h3), zero));
        r.stop[j >> 6] = stop_bits(d, j, n, nlw, &r.wsnl[j >> 6]);
    }
#endif
    for (; j < n; j += 1) {
        u8 ch = d[j];
        if (is_special(ch)) r.sp[j >> 6] |= 1ULL << (j & 63);
        if (ch != '\n') continue;
        r.nl[j >> 6] |= 1ULL << (j & 63);
        u8 c = (j + 1 < n) ? (u8)(d[j + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) r.stop[j >> 6] |= 1ULL << (j & 63);
        if (j >= 1 && is_line_ws(d[j - 1])) r.wsnl[j >> 6] |= 1ULL << (j & 63);
    }
    return r;
}

static void leaf_sp(const u8 *d, isize nn, u64 *sp) {
    isize words = (nn + 63) >> 6;
    if (words == 0) words = 1;
    sp[words - 1] = 0;
    isize j = 0;
#if defined(__aarch64__)
    uint8x16_t lo_lut = vld1q_u8(g_lo_lut), hi_lut = vld1q_u8(g_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F);
    for (; j + 64 <= nn; j += 64) {
        uint8x16_t a0 = vld1q_u8(d + j), a1 = vld1q_u8(d + j + 16);
        uint8x16_t a2 = vld1q_u8(d + j + 32), a3 = vld1q_u8(d + j + 48);
        uint8x16_t l0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib)), h0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
        uint8x16_t l1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib)), h1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
        uint8x16_t l2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib)), h2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
        uint8x16_t l3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib)), h3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));
        sp[j >> 6] = bits64(vtstq_u8(l0, h0), vtstq_u8(l1, h1), vtstq_u8(l2, h2), vtstq_u8(l3, h3));
    }
#elif defined(__wasm_simd128__)
    v128_t lo_lut = wasm_v128_load(g_lo_lut), hi_lut = wasm_v128_load(g_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    for (; j + 64 <= nn; j += 64) {
        v128_t a0 = wasm_v128_load(d + j), a1 = wasm_v128_load(d + j + 16);
        v128_t a2 = wasm_v128_load(d + j + 32), a3 = wasm_v128_load(d + j + 48);
        v128_t l0 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a0, nib)), h0 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a0, 4));
        v128_t l1 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a1, nib)), h1 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a1, 4));
        v128_t l2 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a2, nib)), h2 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a2, 4));
        v128_t l3 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a3, nib)), h3 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a3, 4));
        sp[j >> 6] = wasm_bits64(
            wasm_i8x16_ne(wasm_v128_and(l0, h0), zero), wasm_i8x16_ne(wasm_v128_and(l1, h1), zero),
            wasm_i8x16_ne(wasm_v128_and(l2, h2), zero), wasm_i8x16_ne(wasm_v128_and(l3, h3), zero));
    }
#endif
    for (; j < nn; j += 1) sp[j >> 6] = (sp[j >> 6] & ~(1ULL << (j & 63)))
                                        | ((u64)(is_special(d[j]) ? 1 : 0) << (j & 63));
}

// Index of the first byte in d[i..e) equal to any of c0..c3, or e. Unlike
// scan_nl_stop/leaf_sp (whole-input, 64B-aligned), this serves arbitrary
// [i, e) sub-spans handed in by per-line scans, so it must never read past
// e: 16B chunks only while a full chunk fits, scalar for the rest (short
// spans fall straight through to the scalar loop). A single-byte search
// passes that byte four times, e.g. find_any4(d, i, e, '\n', '\n', '\n', '\n').
#if defined(__aarch64__)
// Keep the unconsumed bits of a word across inline-token visits. The native
// AArch64 path benefits from avoiding repeated bitmap loads and shifts; WASM
// keeps bits_next because the extra live state costs more on V8.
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

// The final word may contain bits beyond limit. The tokenizer's p < hi loop
// filters them, avoiding a second byte-bound check or a persistent tail mask.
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

// Inline tokenizer over one segment's input range [off, off+len), appending to
// t[count..] (input-absolute offsets) and returning the new count. Jumps between
// specials via the shared doc bitmap `sp` — no per-leaf classify, no copy.
// Only delimiters become tokens; a special that forms nothing stays text by
// emitting nothing. Emphasis-run flanking (prev/next byte) is computed against
// the whole input, not the segment.

static isize scan_inline(String input, isize off, isize len, const u64 *sp,
                           Token *t, isize count, u32 mask,
                           const ParseRules *dl, int seg_has_next) {
    const u8 *d = input.data;
    isize n = input.len;
    isize hi = off + len;
    isize inert_until = off;
    int open_seen = 0;   // a '[' token precedes: only then can ']' or ')' matter
    isize escaped_tick = -1;   // offset of a backtick a backslash escaped
    isize line_end = -1;   // cached '\n'/hi boundary for the '<' autolink scan
#define NLR_PUSH(TK) do { t[count++] = (TK); } while (0)
    // Runs and recognized spans advance past their consumed bytes, so the
    // next bitmap search starts beyond them.
    // Escapes retain their one-byte inert target (except backticks, which may
    // close a code span); visiting and filtering it is cheaper on V8 than
    // advancing the cursor in the escape arm.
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
                    // A physical newline and a seam before another segment both
                    // end a line; the paragraph's final backslash stays literal.
                    if (dl->break_backslash &&
                        ((p + 1 < hi && d[p + 1] == '\n') || (p + 1 == hi && seg_has_next)))
                        NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_BREAK, 0, {0}, 0}));
                    break;
                }
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_ESCAPE, 0, {0}, 0}));
                // Unlike other escaped punctuation, '&' must retain its
                // provenance: a renderer must not decode the following bytes
                // together with it as a named or numeric entity (#14).
                if (dl->escape_amp_raw && d[p + 1] == '&')
                    NLR_PUSH(((Token){(u32)(p + 1), 1, (u8)TOK_RAW_AMP, 0, {0}, 0}));
                // A backtick still has to reach the '`' arm: it may be closing a
                // code span, whose content is taken from the raw bytes between
                // the delimiters, so the backslash belongs to that content. Left
                // inert it would never become a token and the span could not
                // close. Every other escapee is inert as before.
                if (d[p + 1] == '`') { escaped_tick = p + 1; break; }
#if defined(__wasm__)
                // Adjacent escape pairs need no bitmap search between them.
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
            u8 prev = p > 0 ? d[p - 1] : 0;   // absolute: sees the real predecessor
            u8 next = j < n ? d[j] : 0;        // (dead prefix / seam '\n'), as the
            b32 can_open, can_close, word_open, word_close;
            if (!dl->flanking_cm) {
                can_open = next != 0 && !char_is_space(next);   // original lex did
                can_close = prev != 0 && !char_is_space(prev);
                word_open = can_open && is_word_char(prev);
                word_close = can_close && is_word_char(next);
            } else {
                // CommonMark's left/right-flanking rules. Start and end of the
                // run's line count as whitespace, which prev/next == 0 gives.
                //
                // left-flanking:  not followed by whitespace, and either not
                //   followed by punctuation, or preceded by whitespace or
                //   punctuation. right-flanking is the mirror.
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
                    // '_' additionally may not open or close intraword, which is
                    // the rule that keeps snake_case identifiers intact.
                    can_open = left && (!right || ppu);
                    can_close = right && (!left || npu);
                } else {
                    can_open = left;
                    can_close = right;
                }
                // TOKF_WORD_* drives the Markdown-only intraword scoping bound
                // in resolve_tokens. CommonMark has no such rule -- flanking
                // already decided everything -- so leaving these clear makes
                // both guards there no-ops and the resolver needs no change.
                word_open = word_close = 0;
            }
            if (can_open || can_close) {
                u8 fl = (u8)((can_open ? TOKF_CAN_OPEN : 0) | (can_close ? TOKF_CAN_CLOSE : 0)
                           | (word_open ? TOKF_WORD_OPEN : 0) | (word_close ? TOKF_WORD_CLOSE : 0));
                u8 kind = ((j - p) % 2 == 0) ? (u8)TOK_STRONG : (u8)TOK_EMPH;
                NLR_PUSH(((Token){(u32)p, (u32)(j - p), kind, fl, {0}, 0}));
            }
            // Ineligible runs stay text, but their remaining bytes
            // cannot introduce another construct either.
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
            // Line end is stable between consecutive '<' on the same line; p only
            // advances, so recompute only when it crosses the cached boundary.
            if (p >= line_end) {
                line_end = find_any4(d, p + 1, hi, '\n', '\n', '\n', '\n');
            }
            isize le = line_end;
            u8 akind = 0;
            isize alen = scan_angle(d, p, le, &akind, dl->angle_cm);
            // TOK_ANGLE_OPEN asks resolve_tokens for a inline run-wide retry, and that
            // costs the whole paragraph its zero-copy path. In CommonMark the
            // grammar says whether more input could possibly help (-1); in
            // Markdown there is no grammar, so any tag-shaped '<' retries.
            if (alen > 0) {
                NLR_PUSH(((Token){(u32)p, (u32)alen, akind, 0, {0}, 0}));
                // A code span binds tighter than a tag or an autolink, so a
                // backtick inside the body must still be lexed -- otherwise an
                // open span cannot find its closer there (#343, #345). Resuming
                // at p+1 lets the body's specials become real tokens; the
                // resolver then decides which construct wins those bytes, and
                // skips the ones an angle token covers when it wins. Whether the
                // span is open is future information (an opener that never
                // closes must give the tag back), which is exactly why the
                // tokenizer refuses to decide.
                if (!((mask & IM_CODE) &&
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
        case '[': case ']': case '(': case ')': case '{': case '}': {
            int is_curly = ch == '{' || ch == '}';
            if (!(mask & (is_curly ? IM_CURLY : IM_LINK))) break;
            static const u8 one[128] = {
                ['['] = TOK_LINK_OPEN,  [']'] = TOK_LINK_CLOSE,
                [')'] = TOK_PAREN_CLOSE,
                ['{'] = TOK_CURLY_OPEN, ['}'] = TOK_CURLY_CLOSE,
            };
            // Without a '[' before them in this scan, ']' and ')' close
            // nothing, and '(' never does anything on its own: the link
            // parser reads the bytes after ']' itself.
            if (ch == '[') open_seen = 1;
            else if (ch == '(' || (!is_curly && !open_seen)) break;
            NLR_PUSH(((Token){(u32)p, 1, one[ch], 0, {0}, 0}));
            break;
        }
        default:
            break; // not reached: the special set only stops on the cases above
        }
    }
#undef NLR_PUSH
    return count;
}

// Does this range hold a Markdown.pl hard break, "  \n"? wsnl is a superset --
// it fires on any trailing whitespace -- so this separates a real break from a
// line that merely ends in one space. It walks the whitespace line ends rather
// than the bytes, and only when there are any: test/cases/mobydick-hard.md has
// 2,296 of them against 1.2 MB of text and not one real break, so this answers
// "no" in 2,296 byte-pair loads where gating on wsnl alone scanned the document.
static inline int range_has_hard_break(const u8 *d, const u64 *wsnl, isize lo, isize hi) {
    if (!wsnl) return 1;   // no bitmap: cannot rule it out, let the scan decide
    for (isize i = bits_next(wsnl, lo, hi); i < hi; i = bits_next(wsnl, i + 1, hi))
        if (i >= 2 && d[i - 1] == ' ' && d[i - 2] == ' ') return 1;
    return 0;
}

// Only ( ) ] ! among the range's specials: none of them forms anything without
// a '[', which is itself live, so such a leaf is plain text. Stops at the first
// live special, which is usually near the start of a leaf that has one.
//
// Kept apart from scan_inline on purpose. Letting the scan's empty result say
// "plain" cost prose 9% of parse at 0/10 layouts: a plain leaf then pays the
// tokenizer's switch per special where this pays four compares.
static inline int leaf_is_plain(const u8 *d, const u64 *sp, isize lo, isize hi) {
    for (isize q = bits_next(sp, lo, hi); q < hi; q = bits_next(sp, q + 1, hi)) {
        u8 c = d[q];
        if (c != '(' && c != ')' && c != ']' && c != '!') return 0;
    }
    return 1;
}

// The complete leaf is one single-backtick code span. No earlier link or HTML
// opener can own its first backtick. Keep normalization and source-backed chunk
// emission in the ordinary resolver; only avoid lexing the literal interior.
static int code_leaf_tokens(String input, const Seg *seg, Token *tokens) {
    isize lo = seg->off, hi = lo + seg->len;
    const u8 *d = input.data;
    if (hi - lo < 3 || d[lo] != '`' || d[lo + 1] == '`' || d[hi - 1] != '`') return 0;
    if (find_any4(d, lo + 1, hi, '`', '`', '`', '`') != hi - 1) return 0;
    tokens[0] = (Token){.off = (u32)lo, .len = 1, .kind = (u8)TOK_CODE};
    tokens[1] = (Token){.off = (u32)(hi - 1), .len = 1, .kind = (u8)TOK_CODE};
    return 1;
}

static void resolve_segs(Emit *e, MmNode *node, String input, const Seg *segs, isize s0, isize nseg,
                             int allow_break, Arena *a, Arena *scratch,
                             const u64 *doc_sp, const u64 *nl, const u64 *wsnl,
                             const ParseRules *dl) {
    if (nseg <= 0) return;
    isize lo = segs[s0].off, hi = segs[s0 + nseg - 1].off + segs[s0 + nseg - 1].len;
    // A leaf with no live inline-special byte cannot form an inline construct.
    // The document scan has already classified every byte; use that fact before
    // reserving a token array. A single Seg may contain several soft-wrapped
    // lines (the paragraph hop extends it), so use the normal text emitter to
    // preserve MM_JOIN_NL and hard breaks.
    //
    // Several Segs are a container paragraph, one per line. Testing the whole
    // range is exact for them: the stripped prefixes in the gaps are '>' and
    // whitespace, which are not specials. Each seam's '\n' ends the run, a
    // prefix gap after it starts the next one, and a lazy line with no prefix
    // just extends it. Only the leaf's outer whitespace is trimmed.
    if (leaf_is_plain(input.data, doc_sp, lo, hi)) {
        BSTAT(inline_plain, 1);
        BSTAT(inline_plain_bytes, hi - lo);
        BSTAT(inline_single, nseg == 1);
        BSTAT(inline_zero_copy, nseg > 1);
        while (lo < hi && (input.data[lo] == ' ' || input.data[lo] == '\t')) lo += 1;
        while (hi > lo && (input.data[hi - 1] == ' ' || input.data[hi - 1] == '\t')) hi -= 1;
        if (lo >= hi) return;
        int ws_at_nl = !wsnl || bits_next(wsnl, lo, hi) < hi;
        Parser pp = {0};
        pp.e = e;
        pp.gd = input.data;
        pp.doc = input.data;
        pp.arena = a;
        pp.nl = nl;
        pp.multiline = nl && bits_next(nl, lo, hi) < hi;
#ifdef BENCH_STATS
        pp.first_nl = nl ? bits_next(nl, lo, hi) : hi;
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
    isize sum = 0;
    for (isize s = 0; s < nseg; s += 1) sum += segs[s0 + s].len;
    // Tokens, joined bytes and their bitmap live only for this inline run.
    // All callers supply a separate scratch arena; emitted nodes use `a`.
    Arena *sa = scratch;
    u8 *scratch_mark = sa->ptr;
    // At most one token per byte, plus the seams. Whole-code leaves need only
    // their delimiters.
    Token code_tokens[2];
    int code_leaf = nseg == 1 && (dl->inline_mask & IM_CODE) &&
                    code_leaf_tokens(input, &segs[s0], code_tokens);
    Token *t = code_leaf ? code_tokens : arena_alloc_array_nozero(sa, sum + nseg + 1, (isize)sizeof(Token));
    if (!t) return;

    isize count = code_leaf ? 2 : 0;
    for (isize s = 0; !code_leaf && s < nseg; s += 1) {
        const Seg *sg = &segs[s0 + s];
        if (s) {
            const Seg *pr = &segs[s0 + s - 1];
            isize nlpos = pr->off + pr->len; // the '\n' that ended the prior line
            t[count++] = (Token){(u32)nlpos, (u32)(sg->off - nlpos), (u8)TOK_SEAM, (u8)TOKF_SEAM, {0}, 0};
        }
        count = scan_inline(input, sg->off, sg->len, doc_sp, t, count, dl->inline_mask, dl,
                            s + 1 < nseg);
    }
    InlineTokens g = {input.data, lo, hi, t, count, input.len, doc_sp};

    // Which of the three inline run shapes this leaf took, and what the token array
    // actually held against the general path's (2*sum + 2*nseg + 2) reservation.
    // The copy path is the expensive one -- a memcpy, a second special-bitmap
    // build and a second scan_inline over the same content -- so its frequency is
    // the thing worth knowing before touching this code.
    BSTAT(inline_single, nseg == 1);
    BSTAT(inline_tokens, count);

    int copied = 0;
    if (nseg > 1 && !inline_zero_copy_ok(input.data, input.len, t, count)) {
        isize total = sum + nseg - 1;
        // The joined store is only a scanner view: all emitted slices map back
        // to input. Keep it with tokens/bitmap in reusable inline scratch.
        u8 *buf = arena_alloc_nozero(sa, total);
        if (!buf) goto inline_done;
        u64 *lsp = arena_alloc_array_nozero(sa, (total + 63) >> 6, sizeof(u64));
        if (!lsp) goto inline_done; // unsafe zero-copy tokens must never be resolved
        isize bn = 0;
        for (isize s = 0; s < nseg; s += 1) {
            if (s) buf[bn++] = '\n';
            const Seg *sg = &segs[s0 + s];
            __builtin_memcpy(buf + bn, input.data + sg->off, sg->len);
            bn += sg->len;
        }
        leaf_sp(buf, bn, lsp);
        String cb = {buf, bn};
        isize c2 = scan_inline(cb, 0, bn, lsp, t, 0, dl->inline_mask, dl, 0);
        g = (InlineTokens){buf, 0, bn, t, c2, bn, lsp};
        copied = 1;
        BSTAT(inline_copied, 1);
        BSTAT(inline_copied_bytes, bn);
    }
    BSTAT(inline_zero_copy, nseg > 1 && !copied);

    // Does any line end in this leaf carry whitespace? One query off the bitmap
    // scan_nl_stop built (see stop_bits), answering two questions at once.
    //
    // It gates emit_text_run's per-byte hard-break scan, which only pays off
    // when the range holds a "  \n" -- walking the range's newlines here and
    // loading the bytes before each cost 10% of parse on hard-wrapped prose,
    // where paragraphs are many short lines and the answer is almost always
    // "no". The bit is a superset of "  \n", so the gate lets through a
    // paragraph whose only trailing whitespace is a single space; that scan
    // counts the spaces itself and emits nothing, which is why the bitmap does
    // not need the narrower test.
    //
    // And it settles the CommonMark soft-break strip for every text node in the
    // leaf: no whitespace before a line end means nothing to strip, so no
    // per-line processing at all downstream (MM_TEXT_NO_WS_NL).
    //
    // A '\n' at hi (the range's own terminator) is excluded, so whitespace on
    // the paragraph's last line does not count -- same bound as when the break
    // scan ran as a post-pass. The copy path preserves each seg's trailing
    // spaces and puts a real '\n' at the seam, so whitespace present in the copy
    // is always present in the document range too: no missed hit.
    int ws_at_nl = !wsnl || bits_next(wsnl, lo, hi) < hi;
    int hard_break = allow_break && ws_at_nl && range_has_hard_break(input.data, wsnl, lo, hi);
    // Does this leaf hold a line end at all? Asked once here off the same bitmap,
    // rather than once per text run inside it: a run is flushed at every
    // construct boundary, so a link-dense paragraph has many, and on a document
    // of one-line paragraphs every one of those scans would find nothing. A
    // single-line inline run's own newline sits at hi, outside the range, so this is
    // false exactly when no chunk can need splitting.
    int multiline = nl && bits_next(nl, lo, hi) < hi;

    inline_trim(&g);
    Parser pp = {0};
    pp.e = e;
    pp.arena = a;
    pp.scratch = sa;
    pp.allow_break = hard_break;
    pp.dl = dl;
    pp.doc = input.data;
    pp.gd = g.D;
    // Only the copy path needs translation; zero-copy runs slice the document
    // already, and a NULL segs makes p_doc/emit_slice the identity.
    pp.segs = copied ? segs + s0 : NULL;
    pp.nseg = copied ? nseg : 0;
    pp.nl = nl;
#ifdef BENCH_STATS
    pp.first_nl = nl ? bits_next(nl, lo, hi) : hi;
#endif
    pp.multiline = multiline;
    pp.ws_at_nl = ws_at_nl;
    pp.tk_end = g.t + g.n;
    // Far above what any written leaf needs: a brace span costs its own length.
    isize brace_fuel = 64 * g.n + 1024;
    pp.brace_fuel = &brace_fuel;
    resolve_tokens(&pp, node, g, dl->inline_mask);
inline_done:
    sa->ptr = scratch_mark; // preserve sticky OOM while releasing transient bytes
}

static void table_cell_inline(Emit *e, MmNode *cell, String input, String content,
                              Arena *a, Arena *scratch, const u64 *doc_sp,
                              const u64 *nl, const u64 *wsnl, const ParseRules *dl) {
    isize off = content.data - input.data;
    if (content.len <= CHUNK_MAX &&
        leaf_is_plain(input.data, doc_sp, off, off + content.len)) {
        node_set_text(e, cell, content);
        return;
    }

    Seg seg = {(u32)off, (u32)content.len};
    resolve_segs(e, cell, input, &seg, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
}

static inline __attribute__((always_inline)) int atx(String rest, int *level, isize *hs, isize *he, const ParseRules *dl) {
    isize i = 0;
    while (i < rest.len && i < 3 && rest.data[i] == ' ') i += 1; // <=3 lead spaces
    isize h = i;
    while (h < rest.len && rest.data[h] == '#') h += 1;
    isize run = h - i;
    if (run < 1 || run > 6) return 0;
    if (h < rest.len && rest.data[h] != ' ' && rest.data[h] != '\t') return 0;
    isize cs = h;
    while (cs < rest.len && (rest.data[cs] == ' ' || rest.data[cs] == '\t')) cs += 1;
    isize ce = rest.len;
    while (ce > cs && (rest.data[ce - 1] == ' ' || rest.data[ce - 1] == '\t')) ce -= 1;
    isize r = ce;
    while (r > cs && rest.data[r - 1] == '#') r -= 1;
    // CommonMark's closing sequence must be preceded by whitespace, or be the
    // whole content: `# foo#` keeps its '#'. Markdown.pl's _DoHeaders strips any
    // trailing run, which is what the default dialect keeps. An escaped `\#` is
    // not special here -- the run simply isn't whitespace-preceded, and the
    // backslash resolves later with every other inline escape.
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

// A list marker, or `len == 0` for none.
typedef struct {
    isize len;    // core marker plus first whitespace byte, if present
    u8 ordered;
    u8 delim;     // the bullet char, or an ordered marker's '.' / ')'
    u8 digits;    // ordered: how many leading digits, 1-9
    u8 is_one;    // ordered: the number is exactly 1
    u8 empty;     // CM: marker with no content after its optional padding
} ListMarker;

// First-byte reject up front: this serves list opening, sibling matching and
// paragraph interruption, and no marker can begin with
// anything but a bullet char or a digit. Without it a letter-start line -- 64-80%
// of prose lines -- pays the bullet compares, the digit loop and its exit test to
// reach the same answer.
//
// CommonMark additions all live behind `list_cm`: Markdown.pl's marker regex
// is `\d+\.`, so `)` is not a delimiter there, there is no cap on the digit
// count, the number itself carries no meaning (Gruber: "the actual numbers
// you use ... have no effect on the HTML output"), and a marker without
// following whitespace does not make an empty item.
static MM_PARSER_HOT ListMarker list_marker(String content, const ParseRules *dl) {
    ListMarker m = {0};
    if (!content.len) return m;
    u8 f = content.data[0];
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
        goto content_check;
    }
    if (!char_is_digit(f)) return m;
    isize i = 0;
    while (i < content.len && char_is_digit(content.data[i])) i += 1;
    // CommonMark allows at most 9 digits, so `1234567890.` is a paragraph.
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
content_check:
    if (dl->list_cm) {
        isize j = m.len;
        while (j < content.len && (content.data[j] == ' ' || content.data[j] == '\t')) j += 1;
        m.empty = j == content.len;
    }
    return m;
}

// Minimum short prefix that may continue this item. Four-space/tab prefixes keep
// using indent_unit; this only admits a visible 1-3-space alignment. Marker-only
// lines use one post-marker space rather than counting trailing whitespace.
// lead_tab reports a tab in the line's leading run: the caller has already
// walked those bytes, so it answers rather than the run being re-scanned here.
static u8 list_partial_indent(String line, isize marker_start, isize marker_len, b32 lead_tab) {
    if (lead_tab) return 4;
    isize i = marker_start + marker_len; // Markdown always requires a separator
    if (line.data[i - 1] == '\t') return 4;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) {
        if (line.data[i] == '\t') return 4;
        i += 1;
    }
    if (i == line.len) i = marker_start + marker_len;
    return (u8)(i < 4 ? i : 4);
}

typedef struct { u8 indent; IndentCursor content; } CmListStart;

// CM's item continuation is measured from the start of this container level,
// not from the physical beginning of the line. A 1-4-column padding run is
// consumed in full; a longer run contributes just one column, leaving its
// remainder as content (possibly the rest of a tab). A marker-only item has
// the same one-column indent but no initial content to dispatch.
static CmListStart cm_list_start(String line, IndentCursor base,
                                 isize marker_off, ListMarker m) {
    isize core = m.ordered ? m.digits + 1 : 1;
    // At column zero a marker followed by one ASCII space advances byte
    // offsets and columns equally: no tab/padding walk is needed.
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

// A fence opener: 3+ of the fence character. A backtick fence's info string may
// not contain a backtick (CommonMark's rule, and what lets the opener be
// recognized in one pass); a tilde fence's may contain anything. Shared by
// block opening and paragraph interruption. Returns the fence character, or 0 for none,
// so the caller can require the closer to match it.
static u8 fence_opener(String content, const ParseRules *d) {
    if (!d->fenced_code || content.len == 0) return 0;
    u8 c = content.data[0];
    if (c != '`' && c != '~') return 0;
    isize i = 0;
    while (i < content.len && content.data[i] == c) i += 1;
    if (i < 3) return 0;
    if (c == '`') {
        isize j = i;
        while (j < content.len && content.data[j] != '`') j += 1;
        if (j < content.len) return 0;
    }
    return c;
}

// Recognition is shared, but interruption policy depends on where the open
// paragraph lives. This is not the new-block dispatcher: definitions, indented
// code, type-7 HTML and setext underlines do not interrupt here. Setext conversion
// stays with the caller, which owns the paragraph node.
typedef enum {
    PARA_ROOT,       // MD: only nonempty bullets / "1."; CM: other starters too
    PARA_LAZY,       // missing container prefix: retain existing any-list policy
    PARA_MD_QUOTE,   // MD dropped '>': only thematic breaks (fences are disabled)
} ParagraphContext;

// `indent` is in columns. Root callers may pass bytes plus `lead_tab`: a root
// tab always reaches at least column four. Container callers already measure
// columns, including partially consumed tabs. Every recognized first byte is
// nonalphabetic, preserving the paragraph stop-map's continuation shortcut.
static int paragraph_interrupts(String content, isize indent, b32 lead_tab,
                                const u8 *d, isize abs_cs, isize le,
                                const ParseRules *dl, ParagraphContext context) {
    if (!content.len) return 0;
    // Preserve Markdown's indentation-independent root list behavior.
    b32 markdown_root = context == PARA_ROOT && !dl->para_interrupt_cm;
    if (!markdown_root && (indent >= 4 || (context == PARA_ROOT && lead_tab))) return 0;

    u8 f = content.data[0];
    if (context != PARA_MD_QUOTE) {
        ListMarker m = list_marker(content, dl);
        if (m.len) {
            if (context == PARA_LAZY) return 1;
            isize i = m.len;
            while (i < content.len && (content.data[i] == ' ' || content.data[i] == '\t')) i += 1;
            if (i < content.len && (!m.ordered || m.is_one)) return 1;
        }
        if (markdown_root) return 0;
        if (f == '>') return 1;
        if (f == '#') { int lvl; isize hs, he; if (atx(content, &lvl, &hs, &he, dl)) return 1; }
        // Type 7 cannot interrupt; types 1-6 must agree at root and in containers.
        if (dl->html_block_cm && f == '<' && html_block_type_cm(content, 1)) return 1;
    }
    if ((f == '-' || f == '*' || f == '_') && is_hr(d, abs_cs, le)) return 1;
    return fence_opener(content, dl) != 0;
}

typedef struct {
    MmNode *node;
    String pending, ender;
    int depth, type;
} OpenHtmlBlock;

static void close_container_html(Emit *e, MmNode *html, String pending, int type) {
    // A type 1-5 block owns a final blank line too, even at EOF or when its
    // container ends. Prefer its source newline; at EOF without one, record the
    // same virtual line end using the existing MM_JOIN_NL child representation.
    b32 final_blank = type <= 5 && is_blank(pending);
    b32 source_nl = final_blank && pending.data + pending.len < e->doc + e->doc_len &&
                    pending.data[pending.len] == '\n';
    emit_capped(e, (String){pending.data, pending.len + source_nl}, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
    if (final_blank && !source_nl) node_create_join(e, (String){0}, MM_JOIN_NL);
    node_close(e, html);
}

// Cold continuation of an HTML block inside a CommonMark container. Return 1
// when this line belongs to the block. On a blank-line or prefix break close it
// and let the caller reprocess the line as a normal block line instead.
static __attribute__((noinline)) b32 container_html_line(Emit *e, String rest, int matched,
    const Container *stk, OpenHtmlBlock *html) {
    b32 blank = is_blank(rest);
    // An unprefixed blank still belongs to a list item if all surrounding
    // blockquote markers matched. A missing blockquote marker ends the block.
    b32 prefix_broke = matched < html->depth &&
        !(blank && quote_count(stk, matched) >= quote_count(stk, html->depth));
    if (prefix_broke || ((html->type == 6 || html->type == 7) && blank)) {
        close_container_html(e, html->node, html->pending, html->type);
        html->node = NULL;
        return 0;
    }
    // The pending line's physical newline is contiguous with its source slice;
    // the current line begins after its container prefix.
    emit_capped(e, (String){html->pending.data, html->pending.len + 1}, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
    html->pending = rest;
    b32 done = html->type == 1 ? line_has_rawtext_close(rest)
        : (html->type >= 2 && html->type <= 5 && line_has_ender(rest, html->ender));
    if (done) {
        close_container_html(e, html->node, rest, html->type);
        html->node = NULL;
    }
    return 1;
}

typedef struct {
    MmNode *node;       // code fence or Markdown custom block
    int depth;          // container depth when opened
    int count;          // marker run length; zero means a custom block
    u8 marker;          // '`' or '~' for code fences
    isize indent;       // opener indent removed from content lines
} OpenFence;

typedef struct {
    MmNode *node;
    int blanks;         // pending interior blank lines
    isize blank_offset; // start of that run in the source
    b32 blank_at_root;  // whether the run has no container prefix
} OpenIndentedCode;

static inline void close_indented(Emit *emit, OpenIndentedCode *code) {
    node_close(emit, code->node);
    code->node = NULL;
    code->blanks = 0;
}

typedef struct {
    MmNode *node;       // open paragraph; inline children are emitted on close
    Seg *segments;      // source slices for all paragraphs, reused across blocks
    isize count;
    isize first;        // first segment of the open paragraph
} ParagraphState;

// Where a line's text starts when the line is at most three spaces, `>`, one
// optional space and then a letter -- scan_quote's prefix with nothing a block
// could begin with after it. -1 for any other line.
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

// Pipe delimiters are structural before inlines, including inside backticks.
// Cache the next boundary: checking whether a body line belongs to the table
// also does the work of finding its first cell.
typedef struct {
    String line;
    isize start, end;
    b32 piped;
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
    // A lone pipe is one empty cell, not a zero-column row.
    isize start = line.len > 1 && line.data[0] == '|';
    isize end = pipe_boundary(line, start);
    return (PipeRow){line, start, end, start || end < line.len};
}

static b32 pipe_next(PipeRow *r, String *cell) {
    if (r->start >= r->line.len) return 0;
    *cell = str_trim((String){r->line.data + r->start, r->end - r->start});
    r->start = r->end + 1;
    r->end = pipe_boundary(r->line, r->start);
    return 1;
}

static void pipe_emit_row(Emit *e, PipeRow row, PipeRow *divider, String input,
        Arena *a, Arena *scratch, const u64 *sp, const u64 *nl, const u64 *wsnl,
        const ParseRules *dl) {
    MmNode *parent = node_create(e, MM_NODE_TABLE_ROW);
    if (!parent) return;
    String value;
    while (pipe_next(&row, &value)) {
        MmNode *cell = node_create(e, MM_NODE_TABLE_CELL);
        if (!cell) break;
        if (divider) {
            String rule;
            // pipe_table already validated one nonempty divider per header cell.
            if (pipe_next(divider, &rule)) {
                b32 left = rule.data[0] == ':', right = rule.data[rule.len - 1] == ':';
                cell->level = left ? (right ? MM_TABLE_ALIGN_CENTER : MM_TABLE_ALIGN_LEFT)
                                   : (right ? MM_TABLE_ALIGN_RIGHT : MM_TABLE_ALIGN_DEFAULT);
            }
        }
        if (value.len) table_cell_inline(e, cell, input, value, a, scratch, sp, nl, wsnl, dl);
        node_close(e, cell);
    }
    node_close(e, parent);
}

// Returns -1 without emitting anything on a false candidate. Only invoked
// from the existing container-aware setext lookahead at a block boundary.
static __attribute__((noinline)) isize pipe_table(Emit *e, String header, String rule,
        String input, isize pos, const Container *stk, int depth, Arena *a, Arena *scratch,
        const u64 *sp, const u64 *nl, const u64 *wsnl, const ParseRules *dl) {
    u8 last = rule.data[rule.len - 1];
    if (last != '|' && last != '-' && last != ':') return -1;
    // Validate and count in one forward pass. A near miss is ordinary prose:
    // do not run the general escaped-pipe splitter on every candidate cell.
    isize i = rule.data[0] == '|', columns = 0;
    while (i < rule.len) {
        while (i < rule.len && (rule.data[i] == ' ' || rule.data[i] == '\t')) i++;
        if (i < rule.len && rule.data[i] == ':') i++;
        if (i == rule.len || rule.data[i] != '-') return -1;
        do { i++; } while (i < rule.len && rule.data[i] == '-');
        if (i < rule.len && rule.data[i] == ':') i++;
        while (i < rule.len && (rule.data[i] == ' ' || rule.data[i] == '\t')) i++;
        columns++;
        if (i == rule.len) break;
        if (rule.data[i++] != '|') return -1;
    }
    if (!columns) return -1;
    if (header.data[0] == '#') {
        int level; isize hs, he;
        if (atx(header, &level, &hs, &he, dl)) return -1;
    }
    PipeRow head = pipe_row(header);
    if (!head.piped && (columns != 1 || (rule.data[0] != '|' && last != '|'))) return -1;
    PipeRow r = head;
    while (r.start < r.line.len) {
        if (!columns--) return -1;
        r.start = r.end + 1;
        r.end = pipe_boundary(r.line, r.start);
    }
    if (columns) return -1;

    MmNode *table = node_create(e, MM_NODE_TABLE);
    if (!table) return pos;
    ParseRules table_rules = *dl;
    u8 table_escapee[256];
    __builtin_memcpy(table_escapee, dl->escapee, sizeof(table_escapee));
    table_escapee['|'] = 1;
    table_rules.escapee = table_escapee;
    table_rules.table_cell = 1;
    PipeRow divider = pipe_row(rule);
    pipe_emit_row(e, head, &divider, input, a, scratch, sp, nl, wsnl, &table_rules);
    while (pos < input.len && !a->oom && !scratch->oom) {
        isize end = bits_next(nl, pos, input.len);
        String line = {input.data + pos, end - pos};
        IndentCursor cur = {0};
        if (depth && (dl->indent_cm ? match_prefix_cm(stk, depth, line, &cur)
                                    : match_prefix(stk, depth, line, &cur.off)) != depth) break;
        isize column = cur.column;
        cm_cursor_indent(&cur, line.data, line.len);
        if (cur.column - column >= 4) break;
        String text = {line.data + cur.off, line.len - cur.off};
        PipeRow body = pipe_row(text);
        if (!body.piped || body.start >= body.line.len) break;
        // A Markdown block opener still opens a block if its text contains a
        // pipe. An outer pipe makes the author's intent unambiguous.
        u8 first = text.data[0];
        if (first == '>' || (first == '<' && (dl->html_block_cm ? html_block_type_cm(text, 0)
                                            : is_html_block_start(text.data, 0, text.len)))) break;
        if (fence_opener(text, dl)) break;
        if (first == '#') {
            int lvl; isize hs, he;
            if (atx(text, &lvl, &hs, &he, dl)) break;
        }
        if (first == '[' && dl->link_cm) {
            CmRefLocated ref;
            if (scan_ref_def_located(input, pos, cur.off, nl, stk, depth, scratch, dl, &ref)) break;
        } else if (first == '[') {
            String id, url, title; int used_next;
            if (parse_link_def(text, (String){0}, &id, &url, &title, &used_next, dl)) break;
        }
        if ((first == '-' || first == '+' || first == '*' || (first >= '0' && first <= '9')) &&
            list_marker(text, dl).len) break;
        pipe_emit_row(e, body, NULL, input, a, scratch, sp, nl, wsnl, &table_rules);
        pos = end < input.len ? end + 1 : end;
    }
    node_close(e, table);
    return pos;
}

static MmNode *parse_doc(Emit *e, String input, const u64 *nl, const u64 *stop,
                           const u64 *doc_sp, const u64 *wsnl,
                           Arena *a, Arena *scratch, const ParseRules *dl, b32 tables) {
    const u8 *d = input.data;
    isize n = input.len;
    MmNode *doc = node_create(e, MM_NODE_DOC);
    if (!doc) return NULL;

    isize words = (n + 63) >> 6; if (words == 0) words = 1;
    isize lines = 1;
    for (isize w = 0; w < words; w += 1) lines += __builtin_popcountll(nl[w]);
    ParagraphState paragraph = {0};
    paragraph.segments = arena_alloc_tail_array_nozero(a, lines + 1, sizeof(Seg));
    if (!paragraph.segments) return doc;

    Container stk[CONT_MAX];
    int depth = 0;
    OpenIndentedCode indented = {0};
    // Open fenced block: a backtick code fence, or a custom block (a lone '{'
    // line, closed by a lone '}' line). Both are the same shape -- opener line,
    // raw content lines, closer line -- so they share one slot and one per-line
    // check. A zero count is the custom-block closer.
    OpenFence fence = {0};
    // CommonMark raw HTML inside a container is assembled one source-backed
    // line at a time: its physical container prefix must not become HTML text.
    // Keep the last line pending so its terminating '\n' is included only if a
    // following line actually belongs to the block.
    OpenHtmlBlock html = {0};
    b32 indent_cm = dl->indent_cm;

// Reuse the open paragraph's position in the flat preorder AST. Its inline
// children have not been emitted yet, so a multi-line source range can become
// one heading without splicing any nodes.
#define FINISH_PARA(lvl) do { \
    if (paragraph.node) { \
        if (lvl) { paragraph.node->type = MM_NODE_HEADING; paragraph.node->level = (u8)(lvl); } \
        resolve_segs(e, paragraph.node, input, paragraph.segments, paragraph.first, paragraph.count - paragraph.first, 1, \
                     a, scratch, doc_sp, nl, wsnl, dl); \
        node_close(e, paragraph.node); paragraph.node = NULL; \
    } \
} while (0)
#define FLUSH_PARA() FINISH_PARA(0)
#define SETEXT_PARA(lvl) FINISH_PARA(lvl)

    // The setext lookahead below matches the next line's container prefix, and
    // nothing between it and that line's own turn changes the stack (only an ATX
    // heading or a paragraph append can follow it), so that turn takes the
    // result instead of matching the same prefix again.
    isize memo_pos = -1, memo_off = 0;
    int memo_matched = 0;
    IndentCursor memo_cursor = {0};

    CloseSeeks close_seeks = {0};
    isize pos = 0;
    while (pos < n) {
        if (a->oom || scratch->oom) break;
        isize le = bits_next(nl, pos, n);
        String line = {(u8 *)d + pos, le - pos};
        isize adv = le < n ? le + 1 : n; // next line start

        isize off = 0;
        IndentCursor cursor;
        b32 cursor_live = 0;
        int matched = 0;
        String rest = line;
        isize rbase, rcs, rcol, abs_cs;
        b32 rcs_tab;
        String content;
        u8 f0;
        // At the root an unindented letter-start line is neither blank nor a
        // container/block opener. Preserve setext lookahead, but avoid the
        // general prefix/blank/indent dispatch when no raw block is active.
        if (depth == 0 && !fence.node && !html.node && line.len && char_is_alpha(line.data[0])) {
            memo_pos = -1;
            close_indented(e, &indented);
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

        if (html.node && container_html_line(e, rest, matched, stk, &html)) {
            pos = adv;
            continue;
        }

        // ---- open fenced block: raw content until the closing fence -----------
        if (fence.node) {
            if (matched >= fence.depth) {
                isize k = 0;
                while (k < rest.len && rest.data[k] == ' ') k += 1;
                isize i = k;
                b32 closing;
                // Four or more leading spaces makes the line indented content,
                // never a closer -- otherwise `    ```` inside a block would end
                // it instead of being code (#137).
                if (fence.count && k >= 4) closing = 0;
                else if (fence.count) {         // code fence: >= opener's run,
                    // and of the same character -- a `~~~` block is not closed
                    // by backticks, nor the reverse.
                    while (i < rest.len && rest.data[i] == fence.marker) i += 1;
                    closing = (i - k) >= fence.count;
                } else {                        // custom block: a lone '}'
                    closing = i < rest.len && rest.data[i] == '}';
                    i += 1;
                }
                for (isize j = i; closing && j < rest.len; j += 1)
                    if (rest.data[j] != ' ' && rest.data[j] != '\t') closing = 0;
                if (closing) { node_close(e, fence.node); fence.node = NULL; pos = adv; continue; }
                // A blank is interior content and is emitted as it is seen. It is
                // NOT deferred: a fence's extent is its closer, so unlike
                // indented code -- where the blank run *is* the terminator and
                // dropping a trailing one is correct -- no state under which a
                // fence's blank should be discarded exists. Deferring it cost
                // every blank run that a closer, a prefix break or EOF ended
                // (#318).
                if (rest.len == 0) {
                    node_create_join(e, (String){0}, MM_JOIN_NL);
                    pos = adv;
                    continue;
                }
                // Remove up to the opener's indentation in logical columns.
                // Keep the space-only path cheap; tabs reuse the container
                // cursor, including any tab already split by its prefix.
                isize ded = 0;
                while (ded < fence.indent && ded < rest.len && rest.data[ded] == ' ') ded += 1;
                if (fence.count && indent_cm &&
                    ((cursor_live && cursor.partial_tab) ||
                     (ded < fence.indent && ded < rest.len && rest.data[ded] == '\t'))) {
                    IndentCursor code = cursor_live ? cursor : (IndentCursor){0};
                    for (isize col = 0; col < fence.indent; col += 1)
                        if (!cm_cursor_columns(&code, line.data, line.len, 1)) break;
                    int residual = code.partial_tab;
                    ded = code.off - (isize)(rest.data - line.data) + (residual ? 1 : 0);
                    while (residual-- > 0)
                        node_create_join(e, (String){0}, MM_JOIN_SPACE);
                }
                String chunk = {rest.data + ded, rest.len - ded};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                emit_capped(e, chunk, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
                if (le >= n) node_create_join(e, (String){0}, MM_JOIN_NL);
                pos = adv;
                continue;
            }
            // Under-matched prefix: a blank is an interior blank (fence spans
            // it); a non-blank under-match means the prefix broke — close and
            // reprocess the line below.
            if (is_blank(rest) &&
                quote_count(stk, matched) >= quote_count(stk, fence.depth)) {
                // A blank does not close a list item, so an under-matched blank
                // inside one is still interior fence content. A dropped
                // blockquote marker does close the quote, and the fence with it
                // (#128) -- fall through so the blank branch below pops it.
                node_create_join(e, (String){0}, MM_JOIN_NL);
                pos = adv;
                continue;
            }
            node_close(e, fence.node); // close: fenced block done
            fence.node = NULL;
        }

        // ---- blank line: flush; close blockquotes we no longer match ----------
        if (is_blank(rest)) {
            FLUSH_PARA();
            int mq = quote_count(stk, matched), oq = quote_count(stk, depth);
            if (mq < oq) {
                int seen = 0, target = 0;
                for (int k = 0; k < depth; k += 1)
                    if (stk[k].kind == C_QUOTE && ++seen == mq + 1) { target = k; break; }
                while (depth > target) cont_pop(e, stk, &depth);
                close_indented(e, &indented);
            } else if (indented.node) {
                if (indented.blanks == 0) { indented.blank_offset = pos; indented.blank_at_root = depth == 0; }
                indented.blanks += 1; // indented code suspends across blanks
            }
            if (indent_cm) {
                for (int k = 0; k < depth; k += 1) {
                    if (stk[k].kind == C_ITEM && matched <= k &&
                        node_total(e) == node_index(e->a, stk[k].node) + 1)
                        stk[k].empty_blank_break = 1;
                    if (stk[k].kind != C_LIST) continue;
                    // A blank explicitly inside a nested blockquote belongs to
                    // that quote; it cannot loosen its containing list (#320).
                    int in_quote = 0;
                    for (int q = k + 1; q < matched; q += 1)
                        if (stk[q].kind == C_QUOTE) { in_quote = 1; break; }
                    if (!in_quote) stk[k].blank_pending = 1;
                }
            } else {
                // Markdown's existing list-blank rule is a separate dialect.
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

        // ---- unmatched containers: sibling item / lazy continuation / close ---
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
            // CommonMark: a list is a run of items of the *same* type, so a
            // changed bullet character or ordered delimiter ends it and starts
            // another. Declining the sibling branch is the whole implementation
            // -- the fall-through below already pops the item and its list, and
            // the list opener then makes a fresh one. Markdown.pl continues the
            // list whatever the marker, which the Markdown dialect keeps.
            if (sibling && dl->list_cm) {
                // A C_ITEM is always pushed directly onto its C_LIST, so the
                // list is the entry below the one match_prefix stopped at.
                const MmNode *ln = stk[matched - 1].node;
                if (((ln->aux & MM_AUX_ORDERED) != 0) != (mk.ordered != 0) ||
                    (u8)ln->level != mk.delim) sibling = 0;
            }
            if (indent_cm) list_resolve_blank(e, stk, depth, matched, sibling);
            if (sibling) {
                u8 partial_indent = indent_cm ? 4 : list_partial_indent(rest, cs0, mk.len, cs0_tab);
                // Sibling item: any marker continues the same list (Markdown.pl).
                // HR guard: `* * *` / `- - -` parse as a marker + content but are
                // thematic breaks (HR wins over bullet), not sibling items.
                // Flush before popping: the paragraph's inline children belong
                // inside the container being closed, so they must be emitted
                // while it is still open (see the matching order at the two
                // other close sites).
                FLUSH_PARA();
                while (depth > matched) cont_pop(e, stk, &depth);
                close_indented(e, &indented);
                Container *lc = &stk[depth - 1]; // the C_LIST under the popped item
                if (lc->blank_pending) { lc->node->aux |= MM_AUX_LOOSE; lc->blank_pending = 0; }
                MmNode *item = node_create(e, MM_NODE_LIST_ITEM);
                if (!item) { pos = adv; continue; }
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
                goto redispatch;
            }
            // A dropped Markdown quote prefix has narrower interruption rules
            // than other missing container prefixes.
            isize c0_abs = (isize)(c0.data - d);
            ParagraphContext context = uc->kind == C_QUOTE && !dl->para_interrupt_cm
                ? PARA_MD_QUOTE : PARA_LAZY;
            int ends_para = paragraph_interrupts(c0, cs0col, cs0_tab, d, c0_abs, le, dl, context);
            if (paragraph.node && !ends_para) {
                // Lazy continuation into the open paragraph.
                isize s0 = (isize)(c0.data - d);
                paragraph.segments[paragraph.count++] = (Seg){(u32)s0, (u32)(le - s0)};
                pos = adv;
                continue;
            }
            FLUSH_PARA(); // before the pops -- see the sibling-item path above
            while (depth > matched) cont_pop(e, stk, &depth);
            while (depth > 0 && stk[depth - 1].kind == C_LIST) cont_pop(e, stk, &depth);
            close_indented(e, &indented);
        }

        if (indent_cm) {
            if (matched == depth) list_resolve_blank(e, stk, depth, matched, 0);
        } else {
            // Markdown's original rule ratifies every pending blank in scope.
            for (int k = 0; k < depth; k += 1) {
                if (stk[k].kind == C_LIST && stk[k].blank_pending) {
                    stk[k].node->aux |= MM_AUX_LOOSE;
                    stk[k].blank_pending = 0;
                }
            }
        }

    redispatch:;
        // ---- open new blockquote levels ---------------------------------------
        for (;;) {
            if (rest.len == 0 || (rest.data[0] != ' ' && rest.data[0] != '\t' && rest.data[0] != '>')) break;
            int q;
            if (indent_cm) {
                if (!cursor_live) {
                    // Depth-zero fast path: reject or consume the overwhelmingly
                    // common space-only shape before materializing cursor state.
                    isize i = 0;
                    while (i < rest.len && i < 3 && rest.data[i] == ' ') i += 1;
                    if (i < rest.len && rest.data[i] == '>' &&
                        (i + 1 >= rest.len || rest.data[i + 1] != '\t')) {
                        q = (int)(i + 1);
                        if (i + 1 < rest.len && rest.data[i + 1] == ' ') q += 1;
                        cursor = (IndentCursor){q, q, 0};
                        cursor_live = 1;
                    } else {
                        // A tab here ends at column 4 or past it: too deep for a
                        // marker, so only '>' followed by a tab reaches the scan.
                        if (i >= rest.len || rest.data[i] != '>') break;
                        cursor = (IndentCursor){0};
                        cursor_live = 1;
                        q = scan_quote_cm(&cursor, line.data, line.len);
                    }
                } else {
                    q = scan_quote_cm(&cursor, line.data, line.len);
                }
            } else {
                q = scan_quote(rest, 0);
            }
            if (q == 0) break;
            FLUSH_PARA();
            close_indented(e, &indented);
            if (depth >= CONT_MAX) break;
            MmNode *bq = node_create(e, MM_NODE_BLOCKQUOTE);
            if (!bq) break;
            stk[depth++] = (Container){C_QUOTE, 0, 0, 0, 0, bq};
            if (indent_cm) rest = (String){line.data + cursor.off, line.len - cursor.off};
            else rest = (String){rest.data + q, rest.len - q};
        }


        // rest's leading whitespace, walked once: byte length (rcs, the content
        // start for seg building), width in COLUMNS (rcol, tab -> next multiple
        // of 4, which is what indented code tests) and whether the run held a
        // tab at all (rcs_tab, which a list opener's content column needs).
        // Four things wanted this run -- the prefix-only-quote test, the content
        // start, the column count and the tab test -- and each used to walk it
        // again. rcol != rcs does not answer the tab test: a tab landing on a
        // stop advances the column by one, same as a space.
        //
        // Space-only fast path (columns == bytes): the per-byte column math runs
        // only when a tab is actually present in the leading run, so the hot
        // per-line prologue stays the plain byte scan it was before tabs were
        // handled.
        //
        // rbase is rest's absolute offset — rest.data was advanced past any new
        // blockquote markers, so offsets must derive from it, not pos+off.
        rbase = (isize)(rest.data - d);
        rcs = 0;
        while (rcs < rest.len && rest.data[rcs] == ' ') rcs += 1;
        rcol = rcs;
        rcs_tab = 0;
        if (indent_cm && ((cursor_live && cursor.partial_tab) ||
                          (rcs < rest.len && rest.data[rcs] == '\t'))) {
            if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
            if (!cursor.partial_tab) {
                // Whole tabs only: cm_cursor_indent's walk, without the call.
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
        // Prefix-only quote line ("> " with nothing after). Stays ahead of the
        // unguarded content.data[0] reads further down, which rely on it.
        if (rcs >= rest.len) { FLUSH_PARA(); pos = adv; continue; }
        abs_cs = rbase + rcs;                     // content start in input
        content = (String){rest.data + rcs, rest.len - rcs};

        // ---- indented code: >= 4 columns (tab-aware) with no open paragraph ---
        if (rcs > 0 && !paragraph.node) { // first-byte gate: only ws-led lines can qualify
            if (rcol >= 4) {
                if (!indented.node) {
                    indented.node = node_create(e, MM_NODE_CODE_BLOCK);
                    if (!indented.node) { pos = adv; continue; }
                    indented.blanks = 0;
                }
                // A blank line inside indented code keeps the whitespace it has
                // past the 4-column strip (#112). Replaying it here rather than
                // emitting at blank time is forced by the deferral itself: a
                // blank run that ends the block is dropped, so it has to stay
                // pending until content follows. Top level only -- with a
                // container prefix the recorded offset is not the content start
                // on every line of the run, and the residual would count the
                // prefix.
                if (indent_cm && indented.blank_at_root) {
                    isize bp = indented.blank_offset;
                    while (indented.blanks > 0) {
                        isize be = bits_next(nl, bp, n);
                        isize w = 0;
                        for (isize q = bp; q < be; q += 1) w += d[q] == '\t' ? 4 - (w & 3) : 1;
                        for (isize q = 4; q < w; q += 1)
                            node_create_join(e, (String){0}, MM_JOIN_SPACE);
                        node_create_join(e, (String){0}, MM_JOIN_NL);
                        indented.blanks -= 1;
                        bp = be < n ? be + 1 : n;
                    }
                }
                while (indented.blanks > 0) {
                    node_create_join(e, (String){0}, MM_JOIN_NL);
                    indented.blanks -= 1;
                }
                isize j;
                int residual = 0;
                if (indent_cm && rcs_tab) {
                    if (!cursor_live) { cursor = (IndentCursor){0}; cursor_live = 1; }
                    IndentCursor code_cursor = cursor;
                    if (!code_cursor.partial_tab && (code_cursor.column & 3) == 0 &&
                        code_cursor.off < line.len && line.data[code_cursor.off] == '\t') {
                        // A tab on a tab stop is exactly the 4 columns to strip.
                        code_cursor.off += 1;
                        code_cursor.column += 4;
                    } else {
                        (void)cm_cursor_columns(&code_cursor, line.data, line.len, 4);
                    }
                    residual = code_cursor.partial_tab;
                    j = pos + code_cursor.off + (residual ? 1 : 0);
                    while (residual-- > 0)
                        node_create_join(e, (String){0}, MM_JOIN_SPACE);
                } else {
                    j = rbase + indent_unit(d, rbase, n); // trim one unit
                }
                String chunk = {(u8 *)d + j, le - j};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                emit_capped(e, chunk, (u8)MM_NODE_TEXT, (u8)MM_JOIN_NONE);
                if (le >= n) node_create_join(e, (String){0}, MM_JOIN_NL);
                pos = adv;
                continue;
            }
        }
        close_indented(e, &indented);

        // Skip recognizers unless this byte can begin a block marker. Setext
        // lookahead still applies to every ordinary first line of a heading.
        // Quotes, indentation and open code/HTML state are handled above;
        // keep this set in sync with the block recognizers below.
        static const u8 block_initial[256] = {
            ['`'] = 1, ['~'] = 1, ['{'] = 1, ['<'] = 1, ['['] = 1,
            ['='] = 1, ['-'] = 1, ['*'] = 1, ['_'] = 1, ['+'] = 1, ['#'] = 1,
            ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1,
            ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
        };
        f0 = content.data[0];
        if (!block_initial[f0]) goto ordinary_line;

        // ---- fenced block opener, or a custom `{` block -----------------------
        // A code fence is CommonMark's: fence_opener rejects every character in
        // the Markdown dialect, which has 4-space indented code and nothing
        // else. The `{...}` block is mausmark's own and is unconditional -- the
        // inline form needs its closer on the same line, so a line that is
        // nothing but '{' can only be a block opener, and an unclosed one runs
        // to EOF like an unclosed fence.
        //
        // Both are block starters like any other. Markdown's depth-0 paragraph
        // swallows them as literal text; CommonMark's paragraph interruption
        // check stops before them (see the paragraph loop below).
        //
        // One test, not two: a second `content.data[0] == ...` block for braces
        // measured -3.2% AST on brace-free prose (0/10 layouts won), so all
        // three openers share one first-byte gate. `rcs` moved inside because a
        // CommonMark fence may carry 0-3 spaces while `{` may not.
        if (content.data[0] == '`' || content.data[0] == '~' || content.data[0] == '{') {
            u8 fc = fence_opener(content, dl);
            isize count = 0, info_s = 0, info_e = 0;
            b32 brace = 0;
            if (fc) {
                while (count < content.len && content.data[count] == fc) count += 1;
                // Info string: the rest of the line, trimmed. A backtick fence
                // cannot contain a backtick here -- fence_opener already
                // rejected the line if it did.
                info_s = count;
                while (info_s < content.len &&
                       (content.data[info_s] == ' ' || content.data[info_s] == '\t')) info_s += 1;
                info_e = content.len;
                while (info_e > info_s &&
                       (content.data[info_e - 1] == ' ' || content.data[info_e - 1] == '\t')) info_e -= 1;
            } else if (dl->custom_block && rcs == 0 && content.data[0] == '{') {
                brace = 1;
                for (isize j = 1; brace && j < content.len; j += 1)
                    if (content.data[j] != ' ' && content.data[j] != '\t') brace = 0;
            }
            if (fc || brace) {
                FLUSH_PARA();
                fence.node = node_create(e, fc ? MM_NODE_CODE_BLOCK : MM_NODE_CUSTOM);
                if (fence.node) {
                    fence.depth = depth;
                    fence.count = fc ? (int)count : 0; // 0: closes on a lone '}'
                    fence.marker = fc;
                    fence.indent = fc ? rcol : 0;
                    // As a leading MM_NODE_LABEL, the shape link fields already
                    // use: node_link reads it back and reports where the
                    // content children start. Empty is not emitted, so an
                    // absent info string leaves no node behind.
                    // keep_empty = 0: a fence with no info string leaves no node
                    // behind, and unlike a title it has no empty-vs-absent
                    // distinction to preserve.
                    if (fc) emit_link_field(e, MM_NODE_LABEL,
                                            (String){content.data + info_s, info_e - info_s}, 0);
                }
                pos = adv;
                continue;
            }
        }

        // ---- HTML block: raw top-level slice, or prefix-stripped chunks -----
        // Markdown keeps its historical top-level-only HTML rule. CommonMark
        // can start a block inside a quote or item, where every following line
        // must be matched and have its container prefix removed (#174/#175).
        if (content.data[0] == '<' && rcs <= 3 && (depth == 0 || dl->html_block_cm)) {
            // Markdown's rule answers yes/no and carries no type; CommonMark
            // answers which of the seven, and parse_html_block takes 0 for
            // Markdown's.
            int cm_type = dl->html_block_cm ? html_block_type_cm(content, paragraph.node != NULL) : 0;
            int opens = dl->html_block_cm ? cm_type != 0 : is_html_block_start(d, abs_cs, n);
            if (opens) {
                FLUSH_PARA();
                if (depth > 0) {
                    html.node = node_create(e, MM_NODE_HTML_BLOCK);
                    if (!html.node) { pos = adv; continue; }
                    html.depth = depth;
                    html.type = cm_type;
                    html.ender = html_block_ender(content);
                    html.pending = (String){rest.data, rest.len}; // keep own indent
                    b32 end_html = cm_type == 1 ? line_has_rawtext_close(rest)
                        : (cm_type >= 2 && cm_type <= 5 && line_has_ender(rest, html.ender));
                    if (end_html) {
                        close_container_html(e, html.node, html.pending, cm_type);
                        html.node = NULL;
                    }
                    pos = adv;
                    continue;
                }
                // CommonMark starts the block at the line, not at the content:
                // its own 0-3 space indent is content, and only the type
                // detection above wants it stripped. Every later line of the
                // block already keeps its indent -- parse_html_block walks raw
                // lines -- so it was the first line of each block that lost one
                // (#150, #183, #184, #191). depth == 0 here, so rbase is the
                // line start.
                //
                // Markdown.pl passes the indent through too, so the default
                // dialect losing it is a plain bug rather than a dialect call --
                // it rides html_block_cm for now and is on the port list.
                isize hstart = dl->html_block_cm ? rbase : abs_cs;
                isize hpos = hstart;
                MmNode *html_block = parse_html_block(e, input, nl, hstart, &hpos, cm_type, MM_NODE_HTML_BLOCK, &close_seeks);
                node_close(e, html_block); // close: html block's line children done
                pos = hpos;
                continue;
            }
        }

        // ---- link reference definitions ---------------------------------------
        // Content starts with '[' (<=3 lead spaces). parse_link_def handles the
        // bare-url-title-on-next-line case (used_next) and rejects >=4-space
        // indent (indented code). Consecutive defs group into one MM_NODE_REF_DEFS.
        if (dl->link_cm) {
            if (content.data[0] != '[') goto after_ref_defs;
            isize close = find_any4(content.data, 1, content.len, ']', ']', ']', ']');
            int maybe_ref = close >= content.len || // possibly a multi-line label
                (close + 1 < content.len && content.data[close + 1] == ':');
            if (!maybe_ref && close > 0 && close < content.len && content.data[close - 1] == '\\') {
                // The first physical ']' may be escaped; only then pay for the
                // reference-label grammar on an ordinary bracket-start line.
                int end = ref_label_end(content, 1, dl);
                maybe_ref = end >= content.len ||
                    (end + 1 < content.len && content.data[end + 1] == ':');
            }
            if (!maybe_ref) goto after_ref_defs;
        }
        if (dl->link_cm) {
            CmRefLocated ref;
            if (scan_ref_def_located(input, pos, abs_cs - pos, nl, stk, depth, scratch, dl, &ref)) {
                FLUSH_PARA();
                e->has_refs = 1;
                MmNode *refs = node_create(e, MM_NODE_REF_DEFS);
                isize p2 = pos;
                isize next_off = 0;
                u8 *ref_scratch_mark = scratch->ptr;
                CmRefCache ref_cache = {0};
                do {
                    if (refs) emit_ref_def_located(e, ref, input, nl, stk, depth);
                    p2 = ref.end;
                    if (p2 >= n) break;
                    if (depth) {
                        isize e2 = bits_next(nl, p2, n);
                        String next = {(u8 *)d + p2, e2 - p2};
                        IndentCursor next_cur = {0};
                        if (match_prefix_cm(stk, depth, next, &next_cur) != depth) break;
                        isize q = next_cur.off;
                        while (q < next.len && q - next_cur.off < 4 && next.data[q] == ' ') q += 1;
                        if (q >= next.len || next.data[q] != '[') break;
                        next_off = q;
                    } else {
                        // Root groups need no line view or container matching.
                        isize q = p2;
                        while (q < n && q - p2 < 4 && d[q] == ' ') q += 1;
                        if (q >= n || d[q] != '[') break;
                    }
                } while (depth
                    ? scan_ref_def_contained_cached(input, p2, next_off, nl, stk, depth,
                                                   scratch, dl, &ref, &ref_cache)
                    : scan_ref_def_located(input, p2, next_off, nl, stk, depth, scratch, dl, &ref));
                scratch->ptr = ref_scratch_mark;
                node_close(e, refs);
                pos = p2;
                continue;
            }
        }
        if (!dl->link_cm) {
            String defline = {(u8 *)d + rbase, le - rbase};
            isize lead = 0;
            while (lead < defline.len && lead < 4 && defline.data[lead] == ' ') lead += 1;
            // Pre-reject: parse_link_def (and the next-line lookahead below) needs
            // a `]` immediately followed by `:` on this line; without one it always
            // fails. Reference-style link lines (`[text][id]`) start with `[` and
            // hit this path in prose — skip the lookahead+parse when no `]:`.
            int has_colon = 0;
            if (lead < defline.len && defline.data[lead] == '[') {
                isize qend = defline.len - 1; // last q with q+1 still in range
                isize q = lead + 1;
                while (q < qend) {
                    q = find_any4(defline.data, q, qend, ']', ']', ']', ']');
                    if (q >= qend) break;
                    if (defline.data[q + 1] == ':') { has_colon = 1; break; }
                    q += 1;
                }
            }
            if (has_colon) {
                String id, url, title; int used_next = 0;
                String nx = {0};
                isize a2 = le < n ? le + 1 : n;
                if (a2 < n) {
                    isize e2 = bits_next(nl, a2, n);
                    String l2 = {(u8 *)d + a2, e2 - a2};
                    isize o2 = 0; int m2 = depth > 0 ? match_prefix(stk, depth, l2, &o2) : 0;
                    if (m2 == depth) nx = (String){l2.data + o2, l2.len - o2};
                }
                if (parse_link_def(defline, nx, &id, &url, &title, &used_next, dl)) {
                    FLUSH_PARA();
                    e->has_refs = 1;
                    MmNode *refs = node_create(e, MM_NODE_REF_DEFS);
                    isize p2 = pos;
                    for (;;) {
                        if (refs) {
                            MmNode *def = node_create(e, MM_NODE_REF_DEF);
                            if (def) {
                                // A definition is nothing but its three parts,
                                // so they are its only children and its own text
                                // field stays unused -- same shape as a LINK.
                                emit_link_fields(e, url, title, id);
                                node_close(e, def); // close: the def's field children
                            }
                        }
                        { isize ee = bits_next(nl, p2, n); p2 = ee < n ? ee + 1 : n; }
                        if (used_next) { isize ee = bits_next(nl, p2, n); p2 = ee < n ? ee + 1 : n; }
                        if (p2 >= n) break;
                        isize e4 = bits_next(nl, p2, n);
                        String ll = {(u8 *)d + p2, e4 - p2};
                        isize oo = 0; int mm = depth > 0 ? match_prefix(stk, depth, ll, &oo) : 0;
                        if (mm < depth) break;
                        String rr = {ll.data + oo, ll.len - oo};
                        if (is_blank(rr)) break;
                        isize s2 = 0;
                        while (s2 < rr.len && s2 < 4 && rr.data[s2] == ' ') s2 += 1;
                        if (!(s2 < rr.len && rr.data[s2] == '[')) break;
                        String nn2 = {0};
                        isize a3 = e4 < n ? e4 + 1 : n;
                        if (a3 < n) {
                            isize e3 = bits_next(nl, a3, n);
                            String l3 = {(u8 *)d + a3, e3 - a3};
                            isize o3 = 0; int m3 = depth > 0 ? match_prefix(stk, depth, l3, &o3) : 0;
                            if (m3 == depth) nn2 = (String){l3.data + o3, l3.len - o3};
                        }
                        if (!parse_link_def(rr, nn2, &id, &url, &title, &used_next, dl)) break;
                    }
                    node_close(e, refs); // close: ref-def group done
                    pos = p2;
                    continue;
                }
            }
        }
    after_ref_defs:;

        // ---- thematic break ----------------------------------------------------
        if ((f0 == '=' || f0 == '-') && paragraph.node && depth > 0 &&
            dl->para_interrupt_cm && rcol < 4) {
            int lvl = setext_underline_cm(content);
            if (lvl) {
                SETEXT_PARA(lvl);
                pos = adv;
                continue;
            }
        }
        if ((f0 == '*' || f0 == '_' || (f0 == '-' && (!paragraph.node || dl->para_interrupt_cm))) &&
            is_hr(d, abs_cs, le)) {
            FLUSH_PARA();
            node_create(e, MM_NODE_THEMATIC_BREAK);
            pos = adv;
            continue;
        }

        // ---- list opener: marker at content start => MM_NODE_LIST + first item ----
        {
            ListMarker lm = list_marker(content, dl);
            if (lm.len && !(lm.empty && paragraph.node) && depth + 2 <= CONT_MAX) {
                u8 partial_indent = indent_cm ? 4 : list_partial_indent(rest, rcs, lm.len, rcs_tab);
                FLUSH_PARA();
                MmNode *list = node_create(e, MM_NODE_LIST);
                MmNode *item = list ? node_create(e, MM_NODE_LIST_ITEM) : NULL;
                if (!item) { pos = adv; continue; }
                list->aux = (i16)(lm.ordered ? MM_AUX_ORDERED : 0);
                // `level` is the marker character either way: a bullet's
                // `-`/`*`/`+` for the formatter, an ordered list's `.`/`)` for
                // the delimiter a CommonMark consumer needs.
                list->level = lm.delim;
                // An ordered list's start number, as the digit slice rather than
                // a parsed integer -- every text field in this AST is an offset
                // into the document, and `003` vs `3` is the consumer's to
                // decide. Unset for a bullet list, and for an ordered list in the
                // Markdown dialect, where the number carries no meaning.
                if (lm.ordered && dl->list_cm)
                    node_set_text(e, list, (String){content.data, lm.digits});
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
                goto redispatch;
            }
        }

    ordinary_line:
        // ---- setext underline: a fresh line plus its following underline -----
        // CommonMark's open paragraphs are converted by SETEXT_PARA instead.
        // Underlines start with '='/'-', whitespace or a quote prefix.
        // Markdown pipe dividers add only '|' and ':' to that lookahead gate.
        if (adv < n && (d[adv] == '=' || d[adv] == '-' || d[adv] == ' ' ||
                        d[adv] == '\t' || d[adv] == '>' ||
                        (tables && (d[adv] == '|' || d[adv] == ':'))) &&
            (!paragraph.node || !dl->para_interrupt_cm)) {
            isize le2 = bits_next(nl, adv, n);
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
                // An underline may be indented 0-3 columns; at 4 it is indented
                // code / paragraph text, not an underline (cmark and Markdown.pl
                // agree that `Foo\n    ---` stays a paragraph). Columns, not bytes:
                // one tab also reaches 4. Same arithmetic as the indented-code path.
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
                        isize he = le;
                        while (he > abs_cs && (d[he - 1] == ' ' || d[he - 1] == '\t')) he -= 1;
                        Seg s = {(u32)abs_cs, (u32)(he - abs_cs)};
                        resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
                        node_close(e, h); // close: header inline children done
                    }
                    pos = le2 < n ? le2 + 1 : n; // consume both lines
                    continue;
                }
                if (!paragraph.node && tables && col2 < 4 && u2.len &&
                    (u2.data[0] == '|' || u2.data[0] == ':' || u2.data[0] == '-')) {
                    isize end = pipe_table(e, content, u2, input, le2 < n ? le2 + 1 : n,
                                           stk, depth, a, scratch, doc_sp, nl, wsnl, dl);
                    if (end >= 0) { pos = end; continue; }
                }
            }
        }

        // ---- ATX header --------------------------------------------------------
        if (f0 == '#') {
            int lvl; isize hs, he;
            if (atx(rest, &lvl, &hs, &he, dl)) {
                FLUSH_PARA();
                MmNode *h = node_create(e, MM_NODE_HEADING);
                if (h) {
                    h->level = (u8)lvl;
                    Seg s = {(u32)(rbase + hs), (u32)(he - hs)};
                    resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, wsnl, dl);
                    node_close(e, h); // close: header inline children done
                }
                pos = adv;
                continue;
            }
        }

        // ---- paragraph: open (linked now) + append this line's content seg ----
        if (!paragraph.node) {
            paragraph.node = node_create(e, MM_NODE_PARAGRAPH);
            if (!paragraph.node) { pos = adv; continue; }
            paragraph.first = paragraph.count;
        }
        paragraph.segments[paragraph.count++] = (Seg){(u32)abs_cs, (u32)(le - abs_cs)};
        pos = adv;

        // Quote-continuation hop, the depth-0 stop-map hop's counterpart inside a
        // single blockquote, where articles hard-wrap quoted text. In an open
        // paragraph a line that is `>`, maybe one space, then a letter can only
        // continue it -- no block starts with a letter -- unless the line after
        // makes it a setext title, so a line is taken only when its successor has
        // the same shape. Its Seg is the one the loop would build: the prefix
        // scan_quote strips and nothing more. Tabs and nested quotes take the loop.
        if (depth == 1 && stk[0].kind == C_QUOTE) {
            for (;;) {
                isize c1 = quote_text_start(d, pos, n);
                if (c1 < 0) break;
                isize le1 = bits_next(nl, pos, n);
                if (le1 >= n || quote_text_start(d, le1 + 1, n) < 0) break;
                paragraph.segments[paragraph.count++] = (Seg){(u32)c1, (u32)(le1 - c1)};
                BSTAT(quote_hop_lines, 1);
                pos = le1 + 1;
            }
        }

        // At depth 0 a paragraph is blank-delimited (Markdown.pl): swallow every
        // following non-blank line as content — glued block starters (#, >, ---,
        // [id]:, ...) become literal text; only a blank line or an interrupting
        // list marker ends it. CommonMark checks block starts and setext here;
        // inside containers, it checks the same line-by-line in the main loop.
        //
        // Stop-map jump: a letter-start line can never be blank, a marker, or an
        // underline — a run of them is provably all continuation, so swallow the
        // whole run in one bits_next hop (extending the open seg keeps the '\n's
        // as soft-break content). Sound under-approximation: stop bits mark every
        // newline whose next byte is NOT [A-Za-z].
        // Counters: how often a hop is attempted, how often it actually advances,
        // and how many source lines it swallowed. The hop is the soft-wrap fast
        // path -- when it fires, the lines it covers skip the per-line loop below
        // entirely -- so hit rate and run length say whether the loop below is on
        // the hot path at all for a given document shape.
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
                isize le2 = bits_next(nl, pos, n);
                String l2 = {(u8 *)d + pos, le2 - pos};
                if (is_blank(l2)) break;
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
                        SETEXT_PARA(lvl);
                        pos = le2 < n ? le2 + 1 : n;
                        break;
                    }
                }
                if (paragraph_interrupts(c2, cs, lead_tab, d, s0, le2, dl, PARA_ROOT)) break;
                // `cs` is only a classification view. Once a paragraph is open,
                // continuation indentation is content: Daring Fireball's live
                // HTML preserves it in multiline <style>/<img> constructs. At
                // depth zero the physical bytes are contiguous with the current
                // segment, so extend it through this line instead of creating a
                // stripped segment. Besides preserving output, this keeps inline
                // HTML zero-copy across line endings.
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
    }
    if (html.node) {
        close_container_html(e, html.node, html.pending, html.type);
    }
    FLUSH_PARA();
    while (depth > 0) cont_pop(e, stk, &depth); // propagate loose on open lists
    close_indented(e, &indented);
    node_close(e, fence.node);
    node_close(e, doc);   // close: the root spans every node emitted
#undef FLUSH_PARA
#undef SETEXT_PARA
#undef FINISH_PARA
    return doc;
}

// ----------------------------------------------------------------------------
// Public entry: scan substrate + block pass.
//
// Two arenas out of the caller's one buffer, split 3/4 : 1/4:
//
//   main     head -> nodes, and nothing else. Kept exclusive so the nodes form
//                    one unbroken run, which is what lets the flat AST hand
//                    back a single contiguous array.
//            tail -> everything else that outlives the parse: the nl/stop/sp/wsnl
//                    bitmaps, link data, paragraph segments, inline run copies
//                    and their segment maps. Also the renderer's cached
//                    escape bitmap and ref table (see mm_render_html).
//   scratch  transient per-leaf token arrays, rewound per leaf. Still its own
//            arena rather than main's tail: a leaf's token array is live while
//            resolve_segs makes *permanent* tail allocations, so one rewinding
//            bump region could not hold both.
//
// Only the main arena's internal head/tail division is dynamic; the 3/4 : 1/4
// figure is the fixed part. Inline runs and contained-reference probes reclaim
// their own scratch frames; peak scratch is one active phase (including any
// nested label tokens), not the sum of successive phases.
// ----------------------------------------------------------------------------
MmDoc *mm_parse(String input, void *arena_buf, isize arena_size, MmParseMode parse_mode) {
    if (!arena_buf || arena_size <= 0) return NULL;
    // Signed 32-bit scanner lengths and packed-node counters need representable
    // source coordinates, plus headroom for bitmap rounding and inline seams.
    if (input.len < 0 || input.len > INT32_MAX - 64 || (!input.data && input.len)) return NULL;
    isize scratch_size = arena_size / 4;
    isize main_size = main_arena_cap(arena_size - scratch_size);
    Arena *arena = arena_init(arena_buf, main_size);
    if (!arena) return NULL;
    Arena *scratch = arena_init((char *)arena_buf + main_size, scratch_size);
    if (!scratch) return NULL;
    NlStop ns = scan_nl_stop(input, arena);
    if (!ns.nl) return NULL;

    const ParseRules *rules = parse_mode & MM_PARSE_COMMONMARK ? &g_cm_rules : &g_md_rules;
    b32 tables = !(parse_mode & MM_PARSE_NO_TABLE);

    Emit em = {0};
    em.a = arena;
    em.doc = input.data;
    em.doc_len = input.len;
    MmNode *root = parse_doc(&em, input, ns.nl, ns.stop, ns.sp, ns.wsnl, arena, scratch, rules, tables);
    if (!root || arena->oom || scratch->oom) return NULL;

    // The nodes ARE the result: they were written straight into the arena head,
    // in preorder, with skip maintained. Nothing is converted or copied -- the
    // header just points at them.
    MmDoc *doc = arena_alloc_tail(arena, (isize)sizeof(MmDoc));
    if (!doc || arena->oom) return NULL;
    doc->nodes = (MmNode *)arena->base;
    doc->node_count = em.n;
    doc->base = input.data;
    doc->len = input.len;
    doc->arena = arena;
    doc->esc_bits = NULL;
    doc->refs = NULL;
    doc->has_refs = em.has_refs;
    return doc;
}

#include "unicode_classification.inc"
#undef MM_PARSER_HOT

#endif // MM_PARSER_C
