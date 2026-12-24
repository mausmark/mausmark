// Behavioral claims from https://daringfireball.net/projects/markdown/syntax
// (read 2026-10-05). Small, independently written examples, not snapshots of
// current output. See markdown-syntax.md for scope and renderer exceptions.
// Included by test.c after check_html: every case uses the default dialect and
// default HTML mode, never CommonMark or a golden-update mechanism.
static int test_markdown_syntax(void) {
    static const struct {
        const char *claim;
        const char *input;
        const char *html;
    } cases[] = {
        // Inline HTML: block boundaries, opaque blocks, transparent spans.
        {"html/block-between-paragraphs", "Before.\n\n<div>\n*raw*\n</div>\n\nAfter.",
         "<p>Before.</p>\n\n<div>\n*raw*\n</div>\n\n<p>After.</p>"},
        {"html/table-no-paragraph-wrapper", "<table>\n<tr><td>cell</td></tr>\n</table>",
         "<table>\n<tr><td>cell</td></tr>\n</table>"},
        {"html/pre-is-opaque", "<pre>\n**raw** &copy;\n</pre>", "<pre>\n**raw** &copy;\n</pre>"},
        {"html/p-no-extra-wrapper", "<p>*raw*</p>", "<p>*raw*</p>"},
        {"html/block-needs-blank-before", "Before.\n<div>*parsed*</div>",
         "<p>Before.\n<div><em>parsed</em></div></p>"},
        {"html/indented-tag-is-code", "    <div>*raw*</div>",
         "<pre><code>&lt;div&gt;*raw*&lt;/div&gt;\n</code></pre>"},
        // The page asks for blank lines on both sides and unindented tags.
        // These two existing permissive behaviors are exceptions, not evidence
        // that those restrictions have been implemented.
        {"html/no-blank-after-divergence", "<div>\n*raw*\n</div>\nAfter.",
         "<div>\n*raw*\n</div>\n\n<p>After.</p>"},
        {"html/indented-tags-divergence", " <div>\n*raw*\n </div>",
         "<div>\n*raw*\n </div>"},
        {"html/span-in-paragraph", "A <span>*word*</span>.", "<p>A <span><em>word</em></span>.</p>"},
        {"html/cite-and-del", "<cite>_book_</cite> <del>**old**</del>",
         "<p><cite><em>book</em></cite> <del><strong>old</strong></del></p>"},
        {"html/span-in-item", "* <span>*word*</span>", "<ul>\n  <li><span><em>word</em></span></li>\n</ul>"},
        {"html/span-in-heading", "# <cite>_book_</cite>", "<h1><cite><em>book</em></cite></h1>"},
        {"html/native-link-and-image", "Use <a href=\"/x\">x</a> <img src=\"/x\" width=\"12\" height=\"8\">.",
         "<p>Use <a href=\"/x\">x</a> <img src=\"/x\" width=\"12\" height=\"8\">.</p>"},

        // Automatic escaping: prose entities survive; code always escapes.
        {"escaping/named-entity", "&copy;", "<p>&copy;</p>"},
        {"escaping/numeric-entities", "&#169; &#xA9;", "<p>&#169; &#xA9;</p>"},
        {"escaping/bare-ampersand", "AT&T", "<p>AT&amp;T</p>"},
        {"escaping/bare-angle", "4 < 5", "<p>4 &lt; 5</p>"},
        {"escaping/url-ampersand", "[search](/find?n=2&q=bird)",
         "<p><a href=\"/find?n=2&amp;q=bird\">search</a></p>"},
        {"escaping/url-entity", "[search](/find?n=2&amp;q=bird)",
         "<p><a href=\"/find?n=2&amp;q=bird\">search</a></p>"},
        {"escaping/code-span", "`<b>&copy;</b>`", "<p><code>&lt;b&gt;&amp;copy;&lt;/b&gt;</code></p>"},
        {"escaping/code-block", "    <b>&copy;</b>", "<pre><code>&lt;b&gt;&amp;copy;&lt;/b&gt;\n</code></pre>"},

        // Paragraphs and line breaks.
        {"paragraph/single-line", "One.", "<p>One.</p>"},
        {"paragraph/consecutive-lines", "One.\nTwo.\nThree.", "<p>One.\nTwo.\nThree.</p>"},
        {"paragraph/one-blank", "One.\n\nTwo.", "<p>One.</p>\n\n<p>Two.</p>"},
        {"paragraph/multiple-blanks", "One.\n\n\nTwo.", "<p>One.</p>\n\n<p>Two.</p>"},
        {"paragraph/spaces-are-blank", "One.\n   \nTwo.", "<p>One.</p>\n\n<p>Two.</p>"},
        {"paragraph/tabs-are-blank", "One.\n\t\t\nTwo.", "<p>One.</p>\n\n<p>Two.</p>"},
        {"paragraph/mixed-whitespace-blank", "One.\n \t \nTwo.", "<p>One.</p>\n\n<p>Two.</p>"},
        {"paragraph/two-space-break", "One.  \nTwo.", "<p>One. <br />\nTwo.</p>"},
        {"paragraph/more-space-break", "One.    \nTwo.", "<p>One. <br />\nTwo.</p>"},
        {"paragraph/one-space-not-break", "One. \nTwo.", "<p>One. \nTwo.</p>"},
        {"paragraph/backslash-not-break", "One.\\\nTwo.", "<p>One.\\\nTwo.</p>"},

        // Headers: both styles, all levels, arbitrary underline/closing lengths.
        {"heading/setext-h1", "Title\n=====", "<h1>Title</h1>"},
        {"heading/setext-h2", "Title\n-----", "<h2>Title</h2>"},
        {"heading/setext-one-equals", "Title\n=", "<h1>Title</h1>"},
        {"heading/setext-one-dash", "Title\n-", "<h2>Title</h2>"},
        {"heading/setext-two-equals", "Title\n==", "<h1>Title</h1>"},
        {"heading/setext-two-dashes", "Title\n--", "<h2>Title</h2>"},
        {"heading/atx-h1", "# Title", "<h1>Title</h1>"},
        {"heading/atx-h2", "## Title", "<h2>Title</h2>"},
        {"heading/atx-h3", "### Title", "<h3>Title</h3>"},
        {"heading/atx-h4", "#### Title", "<h4>Title</h4>"},
        {"heading/atx-h5", "##### Title", "<h5>Title</h5>"},
        {"heading/atx-h6", "###### Title", "<h6>Title</h6>"},
        {"heading/closing-matching", "## Title ##", "<h2>Title</h2>"},
        {"heading/closing-longer", "### Title ######", "<h3>Title</h3>"},
        {"heading/closing-shorter", "###### Title #", "<h6>Title</h6>"},

        // Blockquotes: wrapped, lazy, nested, and other block elements.
        {"quote/wrapped-two-paragraphs", "> One.\n> Two.\n>\n> Three.\n> Four.",
         "<blockquote>\n  <p>One.\nTwo.</p>\n  <p>Three.\nFour.</p>\n</blockquote>"},
        // Known structural divergence: an unmarked blank splits the quotes.
        {"quote/lazy-two-paragraphs-divergence", "> One.\nTwo.\n\n> Three.\nFour.",
         "<blockquote>\n  <p>One.\nTwo.</p>\n</blockquote>\n\n<blockquote>\n  <p>Three.\nFour.</p>\n</blockquote>"},
        {"quote/nested-and-return", "> Outer.\n>\n> > Inner.\n>\n> Back.",
         "<blockquote>\n  <p>Outer.</p>\n  <blockquote>\n    <p>Inner.</p>\n  </blockquote>\n  <p>Back.</p>\n</blockquote>"},
        {"quote/heading", "> ## Title", "<blockquote>\n  <h2>Title</h2>\n</blockquote>"},
        {"quote/list", "> 1. One\n> 2. Two", "<blockquote>\n  <ol>\n    <li>One</li>\n    <li>Two</li>\n  </ol>\n</blockquote>"},
        {"quote/code", ">     <code>", "<blockquote>\n  <pre><code>&lt;code&gt;\n</code></pre>\n</blockquote>"},
        {"quote/soft-wrap-not-br", "> One\n> Two", "<blockquote>\n  <p>One\nTwo</p>\n</blockquote>"},
        {"quote/hard-break", "> One  \n> Two", "<blockquote>\n  <p>One <br />\nTwo</p>\n</blockquote>"},

        // Lists: spelling is independent of numbering and bullet character.
        {"list/star", "* One\n* Two", "<ul>\n  <li>One</li>\n  <li>Two</li>\n</ul>"},
        {"list/plus", "+ One\n+ Two", "<ul>\n  <li>One</li>\n  <li>Two</li>\n</ul>"},
        {"list/dash", "- One\n- Two", "<ul>\n  <li>One</li>\n  <li>Two</li>\n</ul>"},
        {"list/mixed-bullets", "* One\n+ Two\n- Three", "<ul>\n  <li>One</li>\n  <li>Two</li>\n  <li>Three</li>\n</ul>"},
        {"list/ordered", "1. One\n2. Two\n3. Three", "<ol>\n  <li>One</li>\n  <li>Two</li>\n  <li>Three</li>\n</ol>"},
        {"list/repeated-numbers", "1. One\n1. Two\n1. Three", "<ol>\n  <li>One</li>\n  <li>Two</li>\n  <li>Three</li>\n</ol>"},
        {"list/arbitrary-numbers", "3. One\n1. Two\n8. Three", "<ol>\n  <li>One</li>\n  <li>Two</li>\n  <li>Three</li>\n</ol>"},
        {"list/indent-one", " * One", "<ul>\n  <li>One</li>\n</ul>"},
        {"list/indent-two", "  * One", "<ul>\n  <li>One</li>\n</ul>"},
        {"list/indent-three", "   * One", "<ul>\n  <li>One</li>\n</ul>"},
        {"list/indent-four-is-code", "    * One", "<pre><code>* One\n</code></pre>"},
        {"list/tab-after-marker", "*\tOne", "<ul>\n  <li>One</li>\n</ul>"},
        {"list/ordered-tab-after-marker", "1.\tOne", "<ol>\n  <li>One</li>\n</ol>"},
        {"list/ordered-spaces-after-marker", "1.   One", "<ol>\n  <li>One</li>\n</ol>"},
        {"list/multiple-spaces-after-marker", "*   One", "<ul>\n  <li>One</li>\n</ul>"},
        {"list/no-space-not-marker", "*One\n1.One", "<p>*One\n1.One</p>"},
        {"list/hanging-wrap", "*   One\n    two\n    three\n*   Four", "<ul>\n  <li>One\ntwo\nthree</li>\n  <li>Four</li>\n</ul>"},
        {"list/lazy-wrap", "*   One\ntwo\nthree\n*   Four", "<ul>\n  <li>One\ntwo\nthree</li>\n  <li>Four</li>\n</ul>"},
        {"list/blank-separated-loose", "* One\n\n* Two", "<ul>\n  <li>\n    <p>One</p>\n  </li>\n  <li>\n    <p>Two</p>\n  </li>\n</ul>"},
        {"list/subsequent-paragraph-spaces", "1. One\n\n    Two\n    three\n\n2. Four", "<ol>\n  <li>\n    <p>One</p>\n    <p>Two\nthree</p>\n  </li>\n  <li>\n    <p>Four</p>\n  </li>\n</ol>"},
        {"list/subsequent-paragraph-tab", "* One\n\n\tTwo", "<ul>\n  <li>\n    <p>One</p>\n    <p>Two</p>\n  </li>\n</ul>"},
        {"list/subsequent-paragraph-lazy", "* One\n\n    Two\nthree", "<ul>\n  <li>\n    <p>One</p>\n    <p>Two\nthree</p>\n  </li>\n</ul>"},
        {"list/subsequent-paragraph-needs-indent", "* One\n\nTwo", "<ul>\n  <li>One</li>\n</ul>\n\n<p>Two</p>"},
        {"list/blockquote", "* One\n\n    > Two\n    > three", "<ul>\n  <li>\n    <p>One</p>\n    <blockquote>\n      <p>Two\nthree</p>\n    </blockquote>\n  </li>\n</ul>"},
        {"list/code-eight-spaces", "* One\n\n        <code>", "<ul>\n  <li>\n    <p>One</p>\n    <pre><code>&lt;code&gt;\n</code></pre>\n  </li>\n</ul>"},
        {"list/code-two-tabs", "* One\n\n\t\t<code>", "<ul>\n  <li>\n    <p>One</p>\n    <pre><code>&lt;code&gt;\n</code></pre>\n  </li>\n</ul>"},
        {"list/accidental-number", "1986. A season.", "<ol>\n  <li>A season.</li>\n</ol>"},
        {"list/escaped-period", "1986\\. A season.", "<p>1986. A season.</p>"},

        // Code blocks: literal content, one indent removed, end conditions.
        {"block-code/four-spaces", "Intro.\n\n    code", "<p>Intro.</p>\n\n<pre><code>code\n</code></pre>"},
        {"block-code/one-tab", "\tcode", "<pre><code>code\n</code></pre>"},
        {"block-code/remove-one-indent", "    begin\n        inner\n    end", "<pre><code>begin\n    inner\nend\n</code></pre>"},
        {"block-code/remove-one-tab", "\tbegin\n\t\tinner\n\tend", "<pre><code>begin\n\tinner\nend\n</code></pre>"},
        {"block-code/unindented-end", "    code\nProse.", "<pre><code>code\n</code></pre>\n\n<p>Prose.</p>"},
        {"block-code/eof", "    code\n    more", "<pre><code>code\nmore\n</code></pre>"},
        {"block-code/interior-blank", "    begin\n\n    end", "<pre><code>begin\n\nend\n</code></pre>"},
        {"block-code/markdown-literal", "    *em* **strong** [x](/u) `code`", "<pre><code>*em* **strong** [x](/u) `code`\n</code></pre>"},

        // Horizontal rules: all markers, length, spaces, and lower boundary.
        {"rule/three-dashes", "---", "<hr />"},
        {"rule/three-stars", "***", "<hr />"},
        {"rule/three-underscores", "___", "<hr />"},
        {"rule/more-dashes", "---------", "<hr />"},
        {"rule/more-stars", "*****", "<hr />"},
        {"rule/more-underscores", "_____", "<hr />"},
        {"rule/spaced-dashes", "- - -", "<hr />"},
        {"rule/spaced-stars", "* * *", "<hr />"},
        {"rule/spaced-underscores", "_ _ _", "<hr />"},
        {"rule/two-not-enough", "--", "<p>--</p>"},
        {"rule/not-with-prose", "--- word", "<p>--- word</p>"},

        // Links and reference definitions.
        {"link/inline-title", "A [word](http://example.org/ \"Title\") link.", "<p>A <a href=\"http://example.org/\" title=\"Title\">word</a> link.</p>"},
        {"link/inline-no-title", "[word](http://example.org/)", "<p><a href=\"http://example.org/\">word</a></p>"},
        {"link/relative-path", "See [about](/about/).", "<p>See <a href=\"/about/\">about</a>.</p>"},
        {"link/parentheses-must-be-adjacent", "[word] (/u)", "<p>[word] (/u)</p>"},
        {"reference/full", "[word][id]\n\n[id]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/space-between-brackets", "[word] [id]\n\n[id]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/definition-before", "[id]: /u\n\n[word][id]", "<p><a href=\"/u\">word</a></p>"},
        {"reference/definition-middle", "Before.\n\n[id]: /u\n\n[word][id]\n\nAfter.", "<p>Before.</p>\n\n<p><a href=\"/u\">word</a></p>\n\n<p>After.</p>"},
        {"reference/indent-three", "[word][id]\n\n   [id]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/indent-one", "[word][id]\n\n [id]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/indent-two", "[word][id]\n\n  [id]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/indent-four-is-code", "[word][id]\n\n    [id]: /u", "<p>[word][id]</p>\n\n<pre><code>[id]: /u\n</code></pre>"},
        {"reference/colon-required", "[word][id]\n\n[id] /u", "<p>[word][id]</p>\n\n<p>[id] /u</p>"},
        {"reference/tab-after-colon", "[word][id]\n\n[id]:\t/u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/double-quote-title", "[word][id]\n\n[id]: /u \"Title\"", "<p><a href=\"/u\" title=\"Title\">word</a></p>"},
        {"reference/single-quote-title", "[word][id]\n\n[id]: /u 'Title'", "<p><a href=\"/u\" title=\"Title\">word</a></p>"},
        {"reference/parenthesis-title", "[word][id]\n\n[id]: /u (Title)", "<p><a href=\"/u\" title=\"Title\">word</a></p>"},
        {"reference/angle-url", "[word][id]\n\n[id]: <http://example.org/> \"Title\"", "<p><a href=\"http://example.org/\" title=\"Title\">word</a></p>"},
        {"reference/next-line-title-spaces", "[word][id]\n\n[id]: /long/path\n    \"Title\"", "<p><a href=\"/long/path\" title=\"Title\">word</a></p>"},
        {"reference/next-line-title-tab", "[word][id]\n\n[id]: /long/path\n\t\"Title\"", "<p><a href=\"/long/path\" title=\"Title\">word</a></p>"},
        {"reference/unused-definition-hidden", "Before.\n\n[id]: /u \"Title\"\n\nAfter.", "<p>Before.</p>\n\n<p>After.</p>"},
        {"reference/definition-only-hidden", "[id]: /u", ""},
        {"reference/label-letters-numbers-spaces-punctuation", "[word][Release 2.0!]\n\n[Release 2.0!]: /u", "<p><a href=\"/u\">word</a></p>"},
        {"reference/case-insensitive", "[one][a] [two][A]\n\n[a]: /u", "<p><a href=\"/u\">one</a> <a href=\"/u\">two</a></p>"},
        {"reference/collapsed", "[Site][]\n\n[Site]: /u", "<p><a href=\"/u\">Site</a></p>"},
        {"reference/collapsed-multiple-words", "Visit [Some Site][].\n\n[Some Site]: /u", "<p>Visit <a href=\"/u\">Some Site</a>.</p>"},
        {"reference/multiple-definitions", "[one] [1] and [two] [2].\n\n  [1]: /a \"A\"\n  [2]: /b \"B\"", "<p><a href=\"/a\" title=\"A\">one</a> and <a href=\"/b\" title=\"B\">two</a>.</p>"},
        {"reference/collapsed-equivalent", "[one][] and [two][].\n\n  [ONE]: /a \"A\"\n  [TWO]: /b \"B\"", "<p><a href=\"/a\" title=\"A\">one</a> and <a href=\"/b\" title=\"B\">two</a>.</p>"},
        {"reference/inline-equivalent", "[one](/a \"A\") and [two](/b \"B\").", "<p><a href=\"/a\" title=\"A\">one</a> and <a href=\"/b\" title=\"B\">two</a>.</p>"},

        // Emphasis.
        {"emphasis/single-star", "*word*", "<p><em>word</em></p>"},
        {"emphasis/single-underscore", "_word_", "<p><em>word</em></p>"},
        {"emphasis/double-star", "**word**", "<p><strong>word</strong></p>"},
        {"emphasis/double-underscore", "__word__", "<p><strong>word</strong></p>"},
        {"emphasis/matching-character-required", "*word_", "<p>*word_</p>"},
        {"emphasis/matching-strong-character-required", "**word__", "<p>**word__</p>"},
        {"emphasis/intraword-star", "un*really*believable", "<p>un<em>really</em>believable</p>"},
        {"emphasis/intraword-underscore", "un_really_believable", "<p>un<em>really</em>believable</p>"},
        {"emphasis/spaced-star-literal", "a * b * c", "<p>a * b * c</p>"},
        {"emphasis/spaced-underscore-literal", "a _ b _ c", "<p>a _ b _ c</p>"},
        {"emphasis/escaped-delimiters", "\\*word\\* \\_word\\_", "<p>*word* _word_</p>"},

        // Code spans.
        {"span-code/in-paragraph", "Use `call()` now.", "<p>Use <code>call()</code> now.</p>"},
        {"span-code/literal-tick", "``A ` here``", "<p><code>A ` here</code></p>"},
        {"span-code/padded-tick", "`` ` ``", "<p><code>`</code></p>"},
        {"span-code/padded-tick-string", "`` `foo` ``", "<p><code>`foo`</code></p>"},
        {"span-code/html-tag", "Avoid `<blink>`.", "<p>Avoid <code>&lt;blink&gt;</code>.</p>"},
        {"span-code/entities-are-literal", "`&#8212;` and `&mdash;`", "<p><code>&amp;#8212;</code> and <code>&amp;mdash;</code></p>"},
        {"span-code/markdown-literal", "`*word* [x](/u)`", "<p><code>*word* [x](/u)</code></p>"},

        // Images share link destinations/definitions, not their text rendering.
        {"image/inline", "![alt](/img.png)", "<p><img src=\"/img.png\" alt=\"alt\" /></p>"},
        {"image/double-quote-title", "![alt](/img.png \"Title\")", "<p><img src=\"/img.png\" alt=\"alt\" title=\"Title\" /></p>"},
        {"image/single-quote-title", "![alt](/img.png 'Title')", "<p><img src=\"/img.png\" alt=\"alt\" title=\"Title\" /></p>"},
        {"image/reference", "![alt][id]\n\n[id]: /img.png \"Title\"", "<p><img src=\"/img.png\" alt=\"alt\" title=\"Title\" /></p>"},
        {"image/no-bang-is-link", "[alt](/img.png)", "<p><a href=\"/img.png\">alt</a></p>"},

        // Automatic links; email's deterministic rendering is project policy.
        {"autolink/url", "<http://example.org/>", "<p><a href=\"http://example.org/\">http://example.org/</a></p>"},
        {"autolink/email", "<reader@example.org>", "<p><a href=\"mailto:reader@example.org\">reader@example.org</a></p>"},
        {"autolink/bare-url-not-linked", "http://example.org/", "<p>http://example.org/</p>"},
        {"autolink/bare-email-not-linked", "reader@example.org", "<p>reader@example.org</p>"},

        // Backslash escapes: every character in the published escape set.
        {"backslash/backslash", "\\\\", "<p>\\</p>"},
        {"backslash/backtick", "\\`word\\`", "<p>`word`</p>"},
        {"backslash/star", "\\*word\\*", "<p>*word*</p>"},
        {"backslash/underscore", "\\_word\\_", "<p>_word_</p>"},
        {"backslash/braces", "\\{word\\}", "<p>{word}</p>"},
        {"backslash/brackets", "\\[word\\](/u)", "<p>[word](/u)</p>"},
        {"backslash/parentheses", "\\(word\\)", "<p>(word)</p>"},
        {"backslash/hash", "\\# Title", "<p># Title</p>"},
        {"backslash/plus", "\\+ item", "<p>+ item</p>"},
        {"backslash/minus", "\\- item", "<p>- item</p>"},
        {"backslash/dot", "1\\. item", "<p>1. item</p>"},
        {"backslash/bang", "\\![alt](/u)", "<p>!<a href=\"/u\">alt</a></p>"},
        {"backslash/greater-than", "\\> not a quote", "<p>&gt; not a quote</p>"},
        {"backslash/not-all-punctuation", "\\$ \\&", "<p>\\$ \\&amp;</p>"},
    };
    int failed = 0;
    for (isize i = 0; i < (isize)(sizeof cases / sizeof cases[0]); i += 1) {
        int html_failed = check_html(cases[i].input, cases[i].html);
        int ast_failed = da_check(cases[i].input, NULL);
        if (html_failed || ast_failed) {
            eprint_cstr("  Markdown syntax claim: ");
            eprint_cstr(cases[i].claim);
            eprint_cstr("\n");
            failed += 1;
        }
    }
    return failed;
}

// Escaping, reference resolution and mailto/obfuscation belong to renderers,
// not to parser recognition. Pin the source-backed AST contract separately.
TEST(markdown_syntax_raw_fields) {
    MmDoc *doc;
    if (da_check("<reader@example.org>\n\n[word][id]\n\n"
                 "[id]: /u?q=1&x=2 \"Title\"\n\n"
                 "`<b>&copy; *raw*</b>`\n\n<div>\n*raw*\n</div>", &doc)) return 1;
    int emails = 0, refs = 0, defs = 0, code = 0, html = 0;
    for (isize i = 0; i < doc->node_count; i += 1) {
        MmNode nd = ND(doc, i);
        ASSERT(nd.type != MM_NODE_EMPH && nd.type != MM_NODE_STRONG);
        if (nd.type == MM_NODE_LINK) {
            LinkData ld = node_link(doc, i, NULL);
            if (nd.level == MM_REF_AUTOLINK_EMAIL) {
                ASSERT(str_eq(ld.url, S("reader@example.org")));
                emails += 1;
            } else {
                ASSERT(nd.level == MM_REF_FULL);
                ASSERT(str_eq(ld.label, S("id")));
                ASSERT(ld.url.len == 0); // the renderer, not parser, resolves it
                refs += 1;
            }
        } else if (nd.type == MM_NODE_REF_DEF) {
            LinkData ld = node_refdef(doc, i);
            ASSERT(str_eq(ld.url, S("/u?q=1&x=2")));
            ASSERT(str_eq(ld.title, S("Title")));
            ASSERT(str_eq(ld.label, S("id")));
            defs += 1;
        } else if (nd.type == MM_NODE_CODE_SPAN) code += 1;
        else if (nd.type == MM_NODE_HTML_BLOCK) html += 1;
    }
    ASSERT(emails == 1 && refs == 1 && defs == 1 && code == 1 && html == 1);
    return 0;
}
