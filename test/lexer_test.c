// Token-level tests for lex: assert the flat token stream directly
// (off/len/kind), not rendered output.
#include "base.h"
#include "lexer.c"

#include "os.h"
#include "os.c"

static void print(String s) {
    os_write(OS_STDOUT, s);
}
static void print_i64(i64 v) {
    u8 nb[21];
    print(str_from_i64(nb, v));
}

static int g_fail = 0;
static u8 g_arena[1 << 20];

typedef struct { u32 off, len; u8 kind; u8 flags; } TokExp;

static const char *tok_kind_name(u8 k) {
    switch (k) {
        case TOK_TEXT: return "TOK_TEXT";
        case TOK_CODE: return "TOK_CODE";
        case TOK_EMPH: return "TOK_EMPH";
        case TOK_STRONG: return "TOK_STRONG";
        case TOK_LINK_OPEN: return "TOK_LINK_OPEN";
        case TOK_LINK_CLOSE: return "TOK_LINK_CLOSE";
        case TOK_PAREN_OPEN: return "TOK_PAREN_OPEN";
        case TOK_PAREN_CLOSE: return "TOK_PAREN_CLOSE";
        case TOK_BANG: return "TOK_BANG";
        case TOK_AUTOLINK: return "TOK_AUTOLINK";
        case TOK_HTML_INLINE: return "TOK_HTML_INLINE";
        case TOK_ANGLE_OPEN: return "TOK_ANGLE_OPEN";
        case TOK_CURLY_OPEN: return "TOK_CURLY_OPEN";
        case TOK_CURLY_CLOSE: return "TOK_CURLY_CLOSE";
        case TOK_ATX: return "TOK_ATX";
        case TOK_QUOTE: return "TOK_QUOTE";
        case TOK_BULLET: return "TOK_BULLET";
        case TOK_ORDERED: return "TOK_ORDERED";
        case TOK_ITEM_CONT: return "TOK_ITEM_CONT";
        case TOK_FENCE: return "TOK_FENCE";
        case TOK_HR: return "TOK_HR";
        case TOK_BLANK: return "TOK_BLANK";
        case TOK_CODE_BLOCK_LINE: return "TOK_CODE_BLOCK_LINE";
        case TOK_HTML_LINE: return "TOK_HTML_LINE";
        default: return "TOK_UNKNOWN";
    }
}

static void print_tok(u32 off, u32 len, const char *kind, u8 flags) {
    print(S("    [")); print_i64(off); print(S(",")); print_i64(len);
    print(S("] ")); print(str_from_cstr(kind));
    print(S(" f=")); print_i64(flags); print(S("\n"));
}

static void report(const char *name, TokenStream ts, TokExp *exp, isize nexp) {
    // The stream's first token always starts a line — fold that invariant in
    // here; expectations spell out TOKF_AT_LINE_START only from line 2 on.
    if (nexp > 0) exp[0].flags |= (u8)TOKF_AT_LINE_START;
    int ok = !ts.oom && ts.count == nexp;
    for (isize i = 0; ok && i < nexp; i++) {
        Token t = ts.tokens[i];
        if (t.off != exp[i].off || t.len != exp[i].len || t.kind != exp[i].kind ||
            t.flags != exp[i].flags) ok = 0;
    }
    if (ok) {
        print(S("ok   tok: ")); print(str_from_cstr(name)); print(S("\n"));
        return;
    }

    g_fail++;
    print(S("FAIL tok: ")); print(str_from_cstr(name));
    print(S("\n  expected ")); print_i64(nexp); print(S(" tokens:\n"));
    for (isize i = 0; i < nexp; i++)
        print_tok(exp[i].off, exp[i].len, tok_kind_name(exp[i].kind), exp[i].flags);
    print(S("  got ")); print_i64(ts.count); print(S(" tokens:\n"));
    for (isize i = 0; i < ts.count; i++)
        print_tok(ts.tokens[i].off, ts.tokens[i].len,
                  tok_kind_name(ts.tokens[i].kind), ts.tokens[i].flags);
}

static void check_tokens(const char *name, const char *in, isize in_len, TokExp *exp, isize nexp) {
    Arena *a = arena_init(g_arena, sizeof g_arena);
    report(name, lex((String){(u8 *)in, in_len}, a), exp, nexp);
}

static void check_tokens_chunk(const char *name, const char *in, isize in_len, isize chunk, TokExp *exp, isize nexp) {
    Arena *a = arena_init(g_arena, sizeof g_arena);
    report(name, lex_n((String){(u8 *)in, in_len}, a, chunk), exp, nexp);
}

int main(void) {
    // Empty input -> no tokens.
    {
        Arena *a = arena_init(g_arena, sizeof g_arena);
        TokenStream ts = lex((String){(u8 *)"", 0}, a);
        if (!ts.oom && ts.count == 0) print(S("ok   tok: empty input\n"));
        else {
            g_fail++;
            print(S("FAIL tok: empty input (got ")); print_i64(ts.count);
            print(S(" tokens)\n"));
        }
    }

    // ---- Inline delimiters ----
    // *foo*: positions 0='*', 1='f', 2='o', 3='o', 4='*'
    {
        TokExp e1[] = {{0, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {1, 3, (u8)TOK_TEXT, 0}, {4, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}};
        check_tokens("*foo*", "*foo*", 5, e1, countof(e1));
    }
    // **foo**: positions 0='*', 1='*', 2='f', 3='o', 4='o', 5='*', 6='*'
    {
        TokExp e2[] = {{0, 2, (u8)TOK_STRONG, TOKF_CAN_OPEN}, {2, 3, (u8)TOK_TEXT, 0}, {5, 2, (u8)TOK_STRONG, TOKF_CAN_CLOSE}};
        check_tokens("**foo**", "**foo**", 7, e2, countof(e2));
    }
    // `code`: positions 0='`', 1='c', 2='o', 3='d', 4='e', 5='`'
    {
        TokExp e3[] = {{0, 1, (u8)TOK_CODE, 0}, {1, 4, (u8)TOK_TEXT, 0}, {5, 1, (u8)TOK_CODE, 0}};
        check_tokens("`code`", "`code`", 6, e3, countof(e3));
    }
    // ```code```: 10 bytes, positions 0-2='```', 3-6='code', 7-9='```'
    {
        TokExp e4[] = {{0, 3, (u8)TOK_CODE, 0}, {3, 4, (u8)TOK_TEXT, 0}, {7, 3, (u8)TOK_CODE, 0}};
        check_tokens("```code```", "```code```", 10, e4, countof(e4));
    }

    // ---- Escapes ----
    {
        // blah\*blah -> backslash skipped, * becomes part of text
        TokExp e5[] = {{0, 4, (u8)TOK_TEXT, 0}, {5, 5, (u8)TOK_TEXT, 0}};
        check_tokens("blah\\*blah", "blah\\*blah", 10, e5, countof(e5));
    }
    {
        // Lone backslash at end: blah\ -> text "blah\"
        TokExp e6[] = {{0, 5, (u8)TOK_TEXT, 0}};
        check_tokens("blah\\", "blah\\", 5, e6, countof(e6));
    }
    {
        // Backslash before non-escapee: \x -> text "\x"
        TokExp e7[] = {{0, 2, (u8)TOK_TEXT, 0}};
        check_tokens("\\x", "\\x", 2, e7, countof(e7));
    }

    // ---- Curly braces (brace-extension delimiters) ----
    {
        TokExp e8[] = {{0, 1, (u8)TOK_CURLY_OPEN, 0}, {1, 4, (u8)TOK_TEXT, 0}, {5, 1, (u8)TOK_CURLY_CLOSE, 0}};
        check_tokens("{text}", "{text}", 6, e8, countof(e8));
    }

    // ---- Link-like ----
    {
        TokExp e9[] = {{0, 1, (u8)TOK_LINK_OPEN, 0}, {1, 3, (u8)TOK_TEXT, 0}, {4, 1, (u8)TOK_LINK_CLOSE, 0}};
        check_tokens("[foo]", "[foo]", 5, e9, countof(e9));
    }

    // Paragraph with inline: "foo **bar** baz" (15 bytes)
    // Text includes spaces: "foo " at [0,4), "bar" at [6,3), " baz" at [11,4)
    {
        TokExp e10[] = {{0, 4, (u8)TOK_TEXT, 0}, {4, 2, (u8)TOK_STRONG, TOKF_CAN_OPEN}, {6, 3, (u8)TOK_TEXT, 0}, {9, 2, (u8)TOK_STRONG, TOKF_CAN_CLOSE}, {11, 4, (u8)TOK_TEXT, 0}};
        check_tokens("foo **bar** baz", "foo **bar** baz", 15, e10, countof(e10));
    }

    // ---- Block markers ----
    // ATX header with inline: "## foo *bar*\n" (13 bytes with \n)
    // Line is [0,12) (newline at 12), ATX at [0,2), rest " foo *bar*" at [2,12)
    // Inline: " foo " at [2,5), "*" at [7,1), "bar" at [8,3), "*" at [11,1)
    {
        TokExp e11[] = {{0, 2, (u8)TOK_ATX, 0}, {2, 5, (u8)TOK_TEXT, 0}, {7, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {8, 3, (u8)TOK_TEXT, 0}, {11, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}};
        check_tokens("## foo *bar*\n", "## foo *bar*\n", 13, e11, countof(e11));
    }

    // Blockquote with inline: "> foo *bar*\n" (12 bytes: 11 chars + \n)
    // Line [0,11), QUOTE at [0,1), skip space at 1, inline from [2,11) = "foo *bar*"
    {
        TokExp e12[] = {{0, 1, (u8)TOK_QUOTE, 0}, {2, 4, (u8)TOK_TEXT, 0}, {6, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {7, 3, (u8)TOK_TEXT, 0}, {10, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}};
        check_tokens("> foo *bar*\n", "> foo *bar*\n", 12, e12, countof(e12));
    }

    // Bullet list with inline: "- foo *bar*\n" (12 bytes: 11 chars + \n)
    // Line [0,11), BULLET at [0,1), skip space at 1, inline from [2,11) = "foo *bar*"
    {
        TokExp e13[] = {{0, 1, (u8)TOK_BULLET, 0}, {2, 4, (u8)TOK_TEXT, 0}, {6, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {7, 3, (u8)TOK_TEXT, 0}, {10, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}};
        check_tokens("- foo *bar*\n", "- foo *bar*\n", 12, e13, countof(e13));
    }

    // Fenced code block
    {
        TokExp e14[] = {{0, 3, (u8)TOK_FENCE, 0}, {4, 4, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START}};
        check_tokens("```\ncode", "```\ncode", 8, e14, countof(e14));
    }

    // Indented code block - 4 spaces + "code" (8 bytes total, no newline)
    // After trimming 4 spaces, content starts at offset 4, length 4
    {
        TokExp e15[] = {{4, 4, (u8)TOK_CODE_BLOCK_LINE, 0}};
        check_tokens("    code", "    code", 8, e15, countof(e15));
    }

    // Thematic break
    {
        TokExp e16[] = {{0, 3, (u8)TOK_HR, 0}};
        check_tokens("---\n", "---\n", 4, e16, countof(e16));
    }

    // Blank line
    {
        TokExp e17[] = {{0, 0, (u8)TOK_BLANK, 0}};
        check_tokens("\n", "\n", 1, e17, countof(e17));
    }

    // Mixed content: "### Hi\n\nfoo *bar*" (17 bytes)
    // Line 1: [0,6) -> ATX [0,3) + text [3,3) " Hi"
    // Line 2: [7,7) -> BLANK [7,0]
    // Line 3: [8,17) -> text [8,4) "foo ", EMPH [12,1), text [13,3) "bar", EMPH [16,1)
    {
        TokExp e18[] = {
            {0, 3, (u8)TOK_ATX, 0}, {3, 3, (u8)TOK_TEXT, 0},
            {7, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START},
            {8, 4, (u8)TOK_TEXT, TOKF_AT_LINE_START}, {12, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {13, 3, (u8)TOK_TEXT, 0}, {16, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}
        };
        check_tokens("### Hi\n\nfoo *bar*", "### Hi\n\nfoo *bar*", 17, e18, countof(e18));
    }

    // ---- Marker look-alikes: first byte matches a marker but validation
    // fails, so the line is a paragraph and the marker byte(s) stay inline. ----
    {
        // "#tag\n": not ATX (no space after '#'); '#' is inert inline (no
        // delimiter kind), so it stays inside a single unsplit text run.
        TokExp e[] = {{0, 4, (u8)TOK_TEXT, 0}};
        check_tokens("#tag (not atx)", "#tag\n", 5, e, countof(e));
    }
    {
        // "``c\n": 2 backticks (<3) is not a fence; inline code-span delimiter.
        TokExp e[] = {{0, 2, (u8)TOK_CODE, 0}, {2, 1, (u8)TOK_TEXT, 0}};
        check_tokens("``c (not fence)", "``c\n", 4, e, countof(e));
    }

    // Ordered list marker: "1. foo\n" -> ORDERED [0,2)="1.", text "foo" at [3,3)
    {
        TokExp e[] = {{0, 2, (u8)TOK_ORDERED, 0}, {3, 3, (u8)TOK_TEXT, 0}};
        check_tokens("ordered list", "1. foo\n", 7, e, countof(e));
    }

    // ---- Chunk-boundary carries ----
    // Inline run split across a chunk boundary: chunk=64, opening '*' at 60
    // (last chunk-0 word), closing '*' at 64 (first byte of chunk 1). A space
    // before the opener keeps it left-flanking (an intraword '*' is inert).
    {
        char buf[80];
        for (int i = 0; i < 59; i++) buf[i] = 'a';
        buf[59] = ' ';
        mem_copy(buf + 60, "*bar*", 5);
        TokExp e19[] = {
            {0, 60, (u8)TOK_TEXT, 0}, {60, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN},
            {61, 3, (u8)TOK_TEXT, 0}, {64, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}
        };
        check_tokens_chunk("emph pair crosses chunk boundary (chunk=64)", buf, 65, 64, e19, countof(e19));
    }

    // Escape sequence split across a chunk boundary: backslash at 63 (last
    // byte of chunk 0), escaped '*' at 64 (first byte of chunk 1). Exercises
    // skip_one carrying across the chunk loop so the escaped char's own
    // special-bit isn't re-dispatched as a delimiter.
    {
        char buf[80];
        for (int i = 0; i < 63; i++) buf[i] = 'a';
        buf[63] = '\\'; buf[64] = '*'; buf[65] = 'x';
        TokExp e20[] = {{0, 63, (u8)TOK_TEXT, 0}, {64, 2, (u8)TOK_TEXT, 0}};
        check_tokens_chunk("escape crosses chunk boundary (chunk=64)", buf, 66, 64, e20, countof(e20));
    }

    // Long line then blank line, both crossing a 64-byte chunk, exercising the
    // newline-bitmap carry across chunks: "<70 x>\n<70 spaces>\ny".
    {
        static char buf[200];
        isize m = 0;
        for (int k = 0; k < 70; k++) buf[m++] = 'x';
        buf[m++] = '\n';
        for (int k = 0; k < 70; k++) buf[m++] = ' ';
        buf[m++] = '\n';
        buf[m++] = 'y';
        TokExp e[] = {
            {0, 70, (u8)TOK_TEXT, 0}, {71, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START}, {142, 1, (u8)TOK_TEXT, TOKF_AT_LINE_START}
        };
        check_tokens_chunk("long + blank line cross chunk (chunk=64)", buf, m, 64, e, countof(e));
    }

    // ---- Stateful-mode edges ----
    // Indented code block, dedent exit: the dedenting line must be
    // reclassified under NORMAL (not dumped as code-block inline text).
    {
        TokExp e21[] = {
            {4, 4, (u8)TOK_CODE_BLOCK_LINE, 0},
            {9, 1, (u8)TOK_ATX, TOKF_AT_LINE_START}, {10, 5, (u8)TOK_TEXT, 0}
        };
        check_tokens("dedent exit reclassifies", "    code\n# Head\n", 16, e21, countof(e21));
    }

    // Fenced code block, closing fence: the closer line emits a TOK_FENCE (the
    // parser needs the close signal — a following indented-code line would be
    // indistinguishable from fence content otherwise) but no content token.
    {
        TokExp e22[] = {
            {0, 3, (u8)TOK_FENCE, 0}, {4, 4, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START},
            {9, 3, (u8)TOK_FENCE, TOKF_AT_LINE_START}
        };
        check_tokens("fenced code block with closer", "```\ncode\n```\n", 13, e22, countof(e22));
    }

    // =====================================================================
    // MATURITY GAPS — currently FAILING. These pin the token stream a mature
    // lexer must produce; lex today does not, which is why building a parser
    // on top forced raw-line re-scanning (a second pass) instead of consuming
    // lex's stream. Root cause: lex recognizes only the FIRST leading marker
    // on a line, then inline-scans the rest — so nested/compound container
    // prefixes (`> >`, `> -`, `> 1.`) are mis-tokenized. A mature lexer emits
    // the full leading-prefix marker sequence per line, so the parser can build
    // container nesting directly from tokens.
    // =====================================================================

    // Nested blockquote "> > x" (5 bytes): 0='>' 1=' ' 2='>' 3=' ' 4='x'.
    // Two blockquote levels => two QUOTE markers, then the content.
    // TODAY lex emits: QUOTE[0,1], ANGLE_CLOSE[2,1] (the 2nd '>' as inline),
    // TEXT[3,2]=" x" — one quote level, second marker lost as inline text.
    {
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {2, 1, (u8)TOK_QUOTE, 0}, {4, 1, (u8)TOK_TEXT, 0}};
        check_tokens("nested blockquote > > x", "> > x", 5, e, countof(e));
    }

    // Tight nested blockquote ">> x" (4 bytes): 0='>' 1='>' 2=' ' 3='x'.
    // Two levels with no space between markers.
    // TODAY: QUOTE[0,1] then the 2nd '>' inline-scanned as ANGLE_CLOSE.
    {
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {1, 1, (u8)TOK_QUOTE, 0}, {3, 1, (u8)TOK_TEXT, 0}};
        check_tokens("tight nested blockquote >> x", ">> x", 4, e, countof(e));
    }

    // Blockquote containing a bullet "> - x" (5 bytes): 0='>' 1=' ' 2='-' 3=' ' 4='x'.
    // QUOTE prefix then a BULLET marker, then content.
    // TODAY: QUOTE[0,1] then "- x" inline-scanned (the '-' is not recognized as
    // a bullet after the quote prefix).
    {
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {2, 1, (u8)TOK_BULLET, 0}, {4, 1, (u8)TOK_TEXT, 0}};
        check_tokens("blockquote + bullet > - x", "> - x", 5, e, countof(e));
    }

    // Blockquote containing an ordered marker "> 1. x" (6 bytes):
    // 0='>' 1=' ' 2='1' 3='.' 4=' ' 5='x'.
    {
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {2, 2, (u8)TOK_ORDERED, 0}, {5, 1, (u8)TOK_TEXT, 0}};
        check_tokens("blockquote + ordered > 1. x", "> 1. x", 6, e, countof(e));
    }

    // Nested prefix then inline content "> > foo *bar*" (13 bytes):
    // 0='>' 1=' ' 2='>' 3=' ' 4..6="foo" 7=' ' 8='*' 9..11="bar" 12='*'.
    // Both quote markers recognized, then inline tokenized as usual.
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_QUOTE, 0}, {2, 1, (u8)TOK_QUOTE, 0},
            {4, 4, (u8)TOK_TEXT, 0}, {8, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN}, {9, 3, (u8)TOK_TEXT, 0}, {12, 1, (u8)TOK_EMPH, TOKF_CAN_CLOSE}
        };
        check_tokens("nested prefix + inline > > foo *bar*", "> > foo *bar*", 13, e, countof(e));
    }

    // Container state must RESET when a list closes. After a list, a blank, and
    // a top-level paragraph (which closes the list), a top-level indented code
    // block must trim one full indent unit (4), exactly like the no-list case
    // (see the "    code" test above -> CODELINE[4,4]).
    // "- a\n\nx\n\n    code\n" (17 bytes): 0='-' 1=' ' 2='a' 3=\n 4=\n 5='x' 6=\n
    // 7=\n 8..11="    " 12..15="code" 16=\n.
    // TODAY lex sets in_list on the bullet and NEVER resets it, so base_indent
    // stays list_indent(0) and the final code line is emitted UN-trimmed
    // (CODELINE[8,8]="    code") instead of trimmed (CODELINE[12,4]="code").
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_BULLET, 0}, {2, 1, (u8)TOK_TEXT, 0},
            {4, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START},
            {5, 1, (u8)TOK_TEXT, TOKF_AT_LINE_START},
            {7, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START},
            {12, 4, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START}
        };
        check_tokens("in_list resets after list closes", "- a\n\nx\n\n    code\n", 17, e, countof(e));
    }

    // Cross-line container tracking (now PASSING — regression guards).
    // Two-item list: each item's marker closes the prior item and reopens.
    // "- one\n- two": 0='-' 1=' ' 2..4="one" 5=\n 6='-' 7=' ' 8..10="two".
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_BULLET, 0}, {2, 3, (u8)TOK_TEXT, 0},
            {6, 1, (u8)TOK_BULLET, TOKF_AT_LINE_START}, {8, 3, (u8)TOK_TEXT, 0}
        };
        check_tokens("two-item list", "- one\n- two", 11, e, countof(e));
    }
    // Blockquote continuation: the second line re-matches the open quote (emits a
    // QUOTE marker again) rather than treating '>' as inline.
    // "> line one\n> line two": QUOTE + text, QUOTE + text.
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_QUOTE, 0}, {2, 8, (u8)TOK_TEXT, 0},
            {11, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {13, 8, (u8)TOK_TEXT, 0}
        };
        check_tokens("blockquote continuation", "> line one\n> line two", 21, e, countof(e));
    }

    // Fenced code inside a blockquote: continuation lines must match the '>'
    // prefix (emit QUOTE) and strip it from the code content; the closing fence
    // must be recognized after the prefix. "> ```\n> code\n> ```" (18 bytes):
    // 0='>' 1=' ' 2..4="```" 5=\n 6='>' 7=' ' 8..11="code" 12=\n 13='>' 14=' ' 15..17="```".
    // TODAY the stateful code mode is container-blind: line 2 emits CODELINE
    // "> code" (prefix included) and line 3 emits CODELINE "> ```" instead of
    // closing the fence.
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_QUOTE, 0}, {2, 3, (u8)TOK_FENCE, 0},
            {6, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {8, 4, (u8)TOK_CODE_BLOCK_LINE, 0},
            {13, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {15, 3, (u8)TOK_FENCE, 0}
        };
        check_tokens("fenced code in blockquote", "> ```\n> code\n> ```", 18, e, countof(e));
    }

    // Multi-line indented code inside a list item: the item prefix (one unit) and
    // the code indent (4) are stripped from EVERY line, not just the first (the
    // stateful code mode now matches the container prefix on continuation lines).
    // "- item\n\n        line1\n        line2" (35 bytes): 8 spaces before each code line.
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_BULLET, 0}, {2, 4, (u8)TOK_TEXT, 0}, {7, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START},
            {8, 4, (u8)TOK_ITEM_CONT, TOKF_AT_LINE_START}, {16, 5, (u8)TOK_CODE_BLOCK_LINE, 0},
            {22, 4, (u8)TOK_ITEM_CONT, TOKF_AT_LINE_START}, {30, 5, (u8)TOK_CODE_BLOCK_LINE, 0}
        };
        check_tokens("multi-line indented code in list item",
                     "- item\n\n        line1\n        line2", 35, e, countof(e));
    }

    // Lazy paragraph continuation: a col-0 line under an open list item continues
    // the item's paragraph rather than closing the item. "- item\nlazy\n    code"
    // (20 bytes): 0='-' 1=' ' 2..5="item" 6=\n 7..10="lazy" 11=\n 12..15="    " 16..19="code".
    // "lazy" (col 0) keeps the item open; "    code" then matches the item's one-unit
    // indent and its "code" continues the paragraph (indented code cannot interrupt an
    // open paragraph). TODAY lex closes the item at "lazy", making "    code" a
    // top-level CODELINE.
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_BULLET, 0}, {2, 4, (u8)TOK_TEXT, 0},
            {7, 4, (u8)TOK_TEXT, TOKF_AT_LINE_START}, {12, 4, (u8)TOK_ITEM_CONT, TOKF_AT_LINE_START}, {16, 4, (u8)TOK_TEXT, 0}
        };
        check_tokens("lazy continuation in list item", "- item\nlazy\n    code", 20, e, countof(e));
    }

    // =====================================================================
    // PARITY GAPS vs production (lexer.c/parser.c), found while preparing the
    // token stream for the parser. Same methodology as above: pin the mature
    // behavior at the token level, then fix lex.
    // =====================================================================

    // ---- Escape-set parity (original Markdown: \ ` * _ { } [ ] ( ) # + - . !;
    // '"' is NOT escapable, '\' itself IS). ----
    {
        // a\"b: '"' not escapable -> the backslash is literal, one text run.
        TokExp e[] = {{0, 4, (u8)TOK_TEXT, 0}};
        check_tokens("backslash before quote is literal", "a\\\"b", 4, e, countof(e));
    }
    {
        // a\\*b: '\\' escapes the backslash; the '*' after it is a LIVE
        // delimiter with non-space on both sides -> CAN_OPEN|CAN_CLOSE, plus
        // WORD_CLOSE (letter 'b' to the right). Not WORD_OPEN: the left
        // neighbour '\' is punctuation, not a word char.
        TokExp e[] = {
            {0, 1, (u8)TOK_TEXT, 0}, {2, 1, (u8)TOK_TEXT, 0},
            {3, 1, (u8)TOK_EMPH, TOKF_CAN_OPEN | TOKF_CAN_CLOSE | TOKF_WORD_CLOSE}, {4, 1, (u8)TOK_TEXT, 0}
        };
        check_tokens("escaped backslash then live emph", "a\\\\*b", 5, e, countof(e));
    }

    // ---- Tab-aware indented code (indent unit = 4 spaces, or 0-3 spaces then
    // a tab; input is not detabbed). ----
    {
        // "\tcode": one tab = one indent unit -> code, trim exactly the tab.
        TokExp e[] = {{1, 4, (u8)TOK_CODE_BLOCK_LINE, 0}};
        check_tokens("tab-indented code", "\tcode", 5, e, countof(e));
    }
    {
        // "  \tcode": 2 spaces + tab = one unit -> code, trim all three bytes.
        TokExp e[] = {{3, 4, (u8)TOK_CODE_BLOCK_LINE, 0}};
        check_tokens("spaces+tab indented code", "  \tcode", 7, e, countof(e));
    }
    {
        // Continuation line indented with a tab stays in the code block and
        // trims one unit: "    a\n\tb" -> CODELINE "a", CODELINE "b".
        TokExp e[] = {{4, 1, (u8)TOK_CODE_BLOCK_LINE, 0}, {7, 1, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START}};
        check_tokens("tab continuation in indented code", "    a\n\tb", 8, e, countof(e));
    }

    // ---- Fence indent: a fence opens only at indent 0 relative to the
    // container content (production lx_fence_open runs post-prefix). ----
    {
        // " ```" (leading space, top level): NOT a fence -> paragraph, the
        // backtick run is an inline code delimiter.
        TokExp e[] = {{0, 1, (u8)TOK_TEXT, 0}, {1, 3, (u8)TOK_CODE, 0}, {5, 4, (u8)TOK_TEXT, TOKF_AT_LINE_START}};
        check_tokens("space-indented fence is a paragraph", " ```\ncode", 9, e, countof(e));
    }
    {
        // ">  ```": quote marker consumes '>' + one space; the peel path skips
        // remaining indent, so the fence still opens at container-content 0
        // (production consumes up to 3 post-quote spaces -- same outcome).
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {3, 3, (u8)TOK_FENCE, 0}};
        check_tokens("fence after quote prefix + extra space", ">  ```", 6, e, countof(e));
    }
    {
        // Fence inside a list item: opens at item-content indent 0; the
        // continuation lines trim only the item prefix (one unit), never
        // fence indentation. "- ```\n    x\n    ```" (19 bytes).
        TokExp e[] = {
            {0, 1, (u8)TOK_BULLET, 0}, {2, 3, (u8)TOK_FENCE, 0},
            {6, 4, (u8)TOK_ITEM_CONT, TOKF_AT_LINE_START}, {10, 1, (u8)TOK_CODE_BLOCK_LINE, 0},
            {12, 4, (u8)TOK_ITEM_CONT, TOKF_AT_LINE_START}, {16, 3, (u8)TOK_FENCE, 0}
        };
        check_tokens("fence in list item", "- ```\n    x\n    ```", 19, e, countof(e));
    }

    // ---- Blank lines inside fenced code carry a token (zero-length
    // CODE_BLOCK_LINE), so the parser can reconstruct interior blanks. ----
    {
        // "```\na\n\nb\n```": FENCE, "a", blank, "b"; closer emits nothing.
        TokExp e[] = {
            {0, 3, (u8)TOK_FENCE, 0},
            {4, 1, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START},
            {6, 0, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START},
            {7, 1, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START},
            {9, 3, (u8)TOK_FENCE, TOKF_AT_LINE_START}
        };
        check_tokens("blank line inside fence", "```\na\n\nb\n```", 12, e, countof(e));
    }

    // A blank line inside a container-nested fence: the blank has no quote
    // prefix, but blank lines close nothing — the fence and its containers
    // stay open; the blank emits a zero-length code line.
    // "> ```\n> a\n\n> b\n> ```" (20 bytes).
    {
        TokExp e[] = {
            {0, 1, (u8)TOK_QUOTE, 0}, {2, 3, (u8)TOK_FENCE, 0},
            {6, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {8, 1, (u8)TOK_CODE_BLOCK_LINE, 0},
            {10, 0, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START},
            {11, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {13, 1, (u8)TOK_CODE_BLOCK_LINE, 0},
            {15, 1, (u8)TOK_QUOTE, TOKF_AT_LINE_START}, {17, 3, (u8)TOK_FENCE, 0}
        };
        check_tokens("blank line inside quoted fence", "> ```\n> a\n\n> b\n> ```", 20, e, countof(e));
    }

    // ---- HTML block entry uses the Markdown.pl block-tag whitelist and only
    // fires at top level (no open containers). ----
    {
        // "<div>x\n</div>": block tag -> HTML block mode, one HTML_LINE per line.
        TokExp e[] = {{0, 6, (u8)TOK_HTML_LINE, 0}, {7, 6, (u8)TOK_HTML_LINE, TOKF_AT_LINE_START}};
        check_tokens("div opens an HTML block", "<div>x\n</div>", 13, e, countof(e));
    }
    {
        // "<b>x</b>": inline tag -> paragraph; tags become HTML_INLINE spans.
        TokExp e[] = {
            {0, 3, (u8)TOK_HTML_INLINE, 0}, {3, 1, (u8)TOK_TEXT, 0},
            {4, 4, (u8)TOK_HTML_INLINE, 0}
        };
        check_tokens("inline tag stays a paragraph", "<b>x</b>", 8, e, countof(e));
    }
    {
        // "> <b>Lead.</b> x": quote + paragraph with inline HTML (not an HTML
        // block -- containers are open).
        TokExp e[] = {
            {0, 1, (u8)TOK_QUOTE, 0}, {2, 3, (u8)TOK_HTML_INLINE, 0},
            {5, 5, (u8)TOK_TEXT, 0}, {10, 4, (u8)TOK_HTML_INLINE, 0},
            {14, 2, (u8)TOK_TEXT, 0}
        };
        check_tokens("inline HTML in blockquote", "> <b>Lead.</b> x", 16, e, countof(e));
    }

    // ---- Autolinks / inline HTML spans ----
    {
        // "see <http://x> now"
        TokExp e[] = {
            {0, 4, (u8)TOK_TEXT, 0}, {4, 10, (u8)TOK_AUTOLINK, 0}, {14, 4, (u8)TOK_TEXT, 0}
        };
        check_tokens("http autolink", "see <http://x> now", 18, e, countof(e));
    }
    {
        // "<me@x.com>" -> email autolink (line-initial '<' is not an HTML
        // block: 'me' is not a block tag).
        TokExp e[] = {{0, 10, (u8)TOK_AUTOLINK, 0}};
        check_tokens("email autolink", "<me@x.com>", 10, e, countof(e));
    }
    {
        // "a < b": no span -> '<' stays in one text run.
        TokExp e[] = {{0, 5, (u8)TOK_TEXT, 0}};
        check_tokens("lone angle stays text", "a < b", 5, e, countof(e));
    }
    {
        // A tag-shaped '<' that is not self-delimited within its line emits a
        // 1-byte TOK_ANGLE_OPEN: the span may close on a later line of the
        // same graf, so the parser retries the scan graf-wide.
        TokExp e[] = {
            {0, 1, (u8)TOK_ANGLE_OPEN, 0}, {1, 3, (u8)TOK_TEXT, 0},
            {5, 6, (u8)TOK_TEXT, TOKF_AT_LINE_START}
        };
        check_tokens("unclosed tag start emits angle token", "<img\nsrc=1>", 11, e, countof(e));
    }
    {
        // Autolink crossing a 64-byte chunk boundary: '<' at 60, '>' at 69.
        char buf[80];
        for (int i = 0; i < 59; i++) buf[i] = 'a';
        buf[59] = ' ';
        mem_copy(buf + 60, "<http://x>", 10);
        TokExp e[] = {{0, 60, (u8)TOK_TEXT, 0}, {60, 10, (u8)TOK_AUTOLINK, 0}};
        check_tokens_chunk("autolink crosses chunk boundary (chunk=64)", buf, 70, 64, e, countof(e));
    }

    // ---- Inert bytes stay inside text runs (no token splits). ----
    {
        // '.', '-', '+', '#', '>' carry no inline meaning: one text run.
        TokExp e[] = {{0, 13, (u8)TOK_TEXT, 0}};
        check_tokens("inert punctuation unsplit", "a.b c-d +e #f", 13, e, countof(e));
    }
    {
        // '!' is a token only before '[' (image); lone '!' is text.
        TokExp e[] = {{0, 4, (u8)TOK_TEXT, 0}};
        check_tokens("lone bang is text", "a! b", 4, e, countof(e));
    }
    {
        // "![x]": BANG + brackets.
        TokExp e[] = {
            {0, 1, (u8)TOK_BANG, 0}, {1, 1, (u8)TOK_LINK_OPEN, 0},
            {2, 1, (u8)TOK_TEXT, 0}, {3, 1, (u8)TOK_LINK_CLOSE, 0}
        };
        check_tokens("image bang", "![x]", 4, e, countof(e));
    }
    {
        // Intraword '*' runs are LIVE under the relaxed flanking: word chars on
        // both sides -> CAN_OPEN|CAN_CLOSE|WORD_OPEN|WORD_CLOSE. The resolver's
        // within-word rule constrains their pairing.
        u8 iw = (u8)(TOKF_CAN_OPEN | TOKF_CAN_CLOSE | TOKF_WORD_OPEN | TOKF_WORD_CLOSE);
        TokExp e[] = {
            {0, 1, (u8)TOK_TEXT, 0},
            {1, 1, (u8)TOK_EMPH, iw},
            {2, 1, (u8)TOK_TEXT, 0},
            {3, 1, (u8)TOK_EMPH, iw},
            {4, 1, (u8)TOK_TEXT, 0}
        };
        check_tokens("intraword emph is live", "a*b*c", 5, e, countof(e));
    }
    {
        TokExp e[] = {{0, 5, (u8)TOK_TEXT, 0}};
        check_tokens("space-surrounded emph is inert", "a * b", 5, e, countof(e));
    }

    // ---- Classification-order parity (found by the token parser port) ----
    {
        // "* * *" is a thematic break, not nested lists: HR wins over bullet.
        TokExp e[] = {{0, 5, (u8)TOK_HR, 0}};
        check_tokens("spaced HR beats bullet", "* * *", 5, e, countof(e));
    }
    {
        // Four columns of indent win over a list marker: indented code.
        TokExp e[] = {{4, 6, (u8)TOK_CODE_BLOCK_LINE, 0}};
        check_tokens("indented list marker is code", "    * item", 10, e, countof(e));
    }
    {
        // Indent >= 4 with an open paragraph is a lazy continuation even when
        // the content looks like a marker.
        TokExp e[] = {{0, 1, (u8)TOK_TEXT, 0}, {2, 7, (u8)TOK_TEXT, TOKF_AT_LINE_START}};
        check_tokens("indented marker after paragraph is lazy", "p\n    - x", 9, e, countof(e));
    }
    {
        // Quote prefix consumes '>' plus up to 3 spaces; 4 more columns of
        // indent make indented code inside the quote.
        TokExp e[] = {{0, 1, (u8)TOK_QUOTE, 0}, {8, 4, (u8)TOK_CODE_BLOCK_LINE, 0}};
        check_tokens("indented code in quote", ">       code", 12, e, countof(e));
    }
    {
        // A whitespace-only line inside indented code is a BLANK (the parser
        // preserves it via its blank counter), not an all-space code line.
        TokExp e[] = {
            {4, 1, (u8)TOK_CODE_BLOCK_LINE, 0},
            {6, 0, (u8)TOK_BLANK, TOKF_AT_LINE_START},
            {15, 1, (u8)TOK_CODE_BLOCK_LINE, TOKF_AT_LINE_START}
        };
        check_tokens("ws-only line in indented code is blank", "    a\n    \n    b", 16, e, countof(e));
    }

    if (g_fail) {
        print(S("\n")); print_i64(g_fail); print(S(" test(s) FAILED\n"));
        return 1;
    }
    print(S("\nAll lex tests PASSED\n"));
    return 0;
}
