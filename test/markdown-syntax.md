# Original Markdown syntax coverage

Source: [John Gruber's syntax page](https://daringfireball.net/projects/markdown/syntax),
read in full on 2026-10-05. This is the default **Markdown** dialect, not
CommonMark. The page is descriptive rather than a formal specification; its
examples, restrictions and behavioral sentences are requirements to examine,
not a reason to silently change established dialect decisions.

`markdown-syntax.h` supplies 172 named input/expected-HTML cases, plus a raw-field
AST test, through the existing native test runner:

```sh
./build.sh test --sanitize --strict
```

Every case also runs the AST structural/source-slice invariants (`da_check`).
Expectations are explicit, reviewable strings, not output hashes or generated
goldens. A failure prints its claim ID, input, expected HTML and actual HTML.
The examples are independently written, compact probes of the page's rules;
variants and negative boundaries test more than its happy-path examples.

## Behavioral sentence/claim map

IDs below refer to entries in `markdown-syntax.h`. Brace notation lists related
IDs, not a test selection syntax. Several sentences explain the same rule, and
several rules need more than one probe.

### Overview: inline HTML and automatic escaping

| Page claim | Cases |
|---|---|
| Unsupported markup is written as HTML, without switching delimiters. | `html/{block-between-paragraphs,native-link-and-image}` |
| Block-level div/table/pre/p tags do not gain an extra paragraph wrapper. | `html/{block-between-paragraphs,table-no-paragraph-wrapper,pre-is-opaque,p-no-extra-wrapper}` |
| Block HTML must be separated from surrounding prose by blank lines. | `html/{block-between-paragraphs,block-needs-blank-before,no-blank-after-divergence}`; exception below |
| Block start/end tags must be unindented. | `html/{indented-tag-is-code,indented-tags-divergence}`; exception below |
| Markdown formatting is not processed in block HTML. | `html/{block-between-paragraphs,pre-is-opaque,p-no-extra-wrapper}` |
| Span/cite/del tags work in paragraphs, list items and headers. | `html/{span-in-paragraph,cite-and-del,span-in-item,span-in-heading}` |
| Native HTML links and images can replace Markdown syntax. | `html/native-link-and-image` |
| Markdown formatting is processed inside span-level HTML. | `html/{span-in-paragraph,cite-and-del,span-in-item,span-in-heading}` |
| Literal ampersands and left angle brackets require escaping in HTML output. | `escaping/{bare-ampersand,bare-angle}` |
| URL ampersands also require escaping. | `escaping/{url-ampersand,url-entity}` |
| An ampersand belonging to an entity remains unchanged. | `escaping/{named-entity,numeric-entities,url-entity}` |
| Tags remain tags, while comparison operators remain text. | `html/span-in-paragraph`, `escaping/bare-angle` |
| Code spans and blocks always encode ampersands and angle brackets. | `escaping/{code-span,code-block}` |

### Paragraphs and line breaks

| Page claim | Cases |
|---|---|
| A paragraph consists of one or more consecutive text lines. | `paragraph/{single-line,consecutive-lines}` |
| One or more blank lines separate paragraphs. | `paragraph/{one-blank,multiple-blanks}` |
| Space-only and tab-only lines count as blank. | `paragraph/{spaces-are-blank,tabs-are-blank,mixed-whitespace-blank}` |
| Normal paragraphs are not indented with spaces or tabs. | `block-code/{four-spaces,one-tab}` |
| Hard-wrapped paragraph lines do not automatically become br tags. | `paragraph/consecutive-lines`, `quote/soft-wrap-not-br`, `list/{hanging-wrap,lazy-wrap}` |
| Two or more spaces before return insert a br. | `paragraph/{two-space-break,more-space-break,one-space-not-break}`, `quote/hard-break` |
| Wrapping works inside email-style quotes and multi-paragraph items. | `quote/{wrapped-two-paragraphs,lazy-two-paragraphs-divergence}`, `list/{subsequent-paragraph-spaces,subsequent-paragraph-lazy}` |

### Headers

| Page claim | Cases |
|---|---|
| Both Setext and ATX headers are supported. | `heading/{setext-h1,setext-h2,atx-h1,atx-h2}` |
| Equals underline means h1; dash underline means h2. | `heading/{setext-h1,setext-h2}` |
| Any number of underline characters works. | `heading/{setext-one-equals,setext-one-dash,setext-two-equals,setext-two-dashes,setext-h1,setext-h2}` |
| One through six opening hashes determine the level. | `heading/atx-h1` through `heading/atx-h6` |
| Closing hashes are optional, cosmetic, and need not match the opening count. | `heading/{atx-h2,closing-matching,closing-longer,closing-shorter}` |

### Blockquotes

| Page claim | Cases |
|---|---|
| Email-style greater-than markers quote wrapped paragraphs. | `quote/wrapped-two-paragraphs` |
| Only the first line of each wrapped paragraph needs a marker. | `quote/lazy-two-paragraphs-divergence`; single-paragraph lazy continuation works, but the two-paragraph example has a known mismatch |
| Additional quote markers nest quotes, with a return to the outer level. | `quote/nested-and-return` |
| Quotes can contain headings, lists and code blocks. | `quote/{heading,list,code}` |

### Lists

| Page claim | Cases |
|---|---|
| Ordered and unordered lists are supported. | `list/{ordered,star}` |
| Asterisks, pluses and hyphens are interchangeable markers. | `list/{star,plus,dash,mixed-bullets}` |
| Ordered markers are numbers followed by periods. | `list/ordered`, `list/no-space-not-marker` |
| Marker numbers have no effect on published numbering, even with repeats or a non-1 first marker. | `list/{ordered,repeated-numbers,arbitrary-numbers}`; no ol start attribute |
| Markers can be indented by up to three spaces. | `list/{indent-one,indent-two,indent-three,indent-four-is-code}` |
| Markers must be followed by spaces or a tab. | `list/{star,multiple-spaces-after-marker,tab-after-marker,ordered-spaces-after-marker,ordered-tab-after-marker,no-space-not-marker}` |
| Hanging-indented and lazy wrapped items are equivalent. | `list/{hanging-wrap,lazy-wrap}` |
| Adjacent items are tight; blank-separated items gain paragraph wrappers. | `list/{star,blank-separated-loose}` |
| Items can contain multiple paragraphs. | `list/subsequent-paragraph-spaces` |
| Subsequent paragraphs require four spaces or a tab. | `list/{subsequent-paragraph-spaces,subsequent-paragraph-tab,subsequent-paragraph-needs-indent}` |
| Only the first line of a subsequent paragraph needs indentation. | `list/subsequent-paragraph-lazy` |
| A contained blockquote's markers must be indented. | `list/blockquote` |
| A contained code block needs eight spaces or two tabs. | `list/{code-eight-spaces,code-two-tabs}` |
| Number-period-space at line start can accidentally create a list. | `list/accidental-number` |
| Escaping the period prevents that list. | `list/escaped-period` |

### Code blocks and horizontal rules

| Page claim | Cases |
|---|---|
| Code blocks are literal lines wrapped in pre/code, not paragraphs. | `block-code/{four-spaces,markdown-literal}` |
| At least four spaces or one tab starts code. | `block-code/{four-spaces,one-tab,remove-one-indent,remove-one-tab}` |
| One level of indentation is removed, leaving deeper indentation. | `block-code/{remove-one-indent,remove-one-tab}` |
| Code continues until unindented content or EOF. | `block-code/{unindented-end,eof,interior-blank}` |
| Ampersands and angle brackets are encoded, including apparent entities. | `escaping/code-block` |
| Markdown syntax, including asterisks, is not processed in code. | `block-code/markdown-literal` |
| Three or more hyphens, asterisks or underscores alone make a rule. | `rule/{three-dashes,three-stars,three-underscores,more-dashes,more-stars,more-underscores,two-not-enough,not-with-prose}` |
| Spaces between rule markers are allowed. | `rule/{spaced-dashes,spaced-stars,spaced-underscores}` |

### Links and definitions

| Page claim | Cases |
|---|---|
| Links have inline and reference forms, both with bracketed text. | `link/inline-no-title`, `reference/full` |
| Inline parentheses immediately follow the closing bracket. | `link/{inline-no-title,parentheses-must-be-adjacent}` |
| Inline links contain a URL and an optional quoted title. | `link/{inline-title,inline-no-title}` |
| Relative server paths are allowed. | `link/relative-path` |
| A reference uses a second pair of brackets holding its identifier. | `reference/full` |
| A space between bracket pairs is optional. | `reference/{full,space-between-brackets}` |
| A definition can occur anywhere, on its own line. | `reference/{full,definition-before,definition-middle}` |
| A definition identifier can be indented by up to three spaces. | `reference/{full,indent-one,indent-two,indent-three,indent-four-is-code}` |
| Definition syntax has bracketed identifier, colon, whitespace and URL. | `reference/{full,colon-required,tab-after-colon}` |
| Optional titles accept double quotes, single quotes or parentheses. | `reference/{double-quote-title,single-quote-title,parenthesis-title}` |
| A definition URL can be enclosed in angle brackets. | `reference/angle-url` |
| The title may be on the following line, with space/tab padding. | `reference/{next-line-title-spaces,next-line-title-tab}` |
| Definitions are removed from published HTML. | `reference/{unused-definition-hidden,definition-only-hidden}` |
| Definition names accept letters, numbers, spaces and punctuation. | `reference/label-letters-numbers-spaces-punctuation` |
| Definition matching is case insensitive. | `reference/case-insensitive` |
| Empty reference brackets use the link text as the identifier. | `reference/collapsed` |
| Collapsed references also work for multiword link text. | `reference/collapsed-multiple-words` |
| Numeric explicit references, implicit references and inline links yield the same links/titles. | `reference/{multiple-definitions,collapsed-equivalent,inline-equivalent}` |

### Emphasis, code spans and images

| Page claim | Cases |
|---|---|
| Single star/underscore means em; doubled means strong. | `emphasis/{single-star,single-underscore,double-star,double-underscore}` |
| Opening and closing emphasis markers must use the same character. | `emphasis/{matching-character-required,matching-strong-character-required}` |
| Emphasis works inside words. | `emphasis/{intraword-star,intraword-underscore}` |
| Space-surrounded star/underscore stays literal. | `emphasis/{spaced-star-literal,spaced-underscore-literal}` |
| Backslash escapes make would-be emphasis delimiters literal. | `emphasis/escaped-delimiters` |
| Backticks produce inline code inside a paragraph. | `span-code/in-paragraph` |
| Multiple backticks allow literal backticks in code. | `span-code/literal-tick` |
| Padding after/before delimiters permits initial/final literal backticks. | `span-code/{padded-tick,padded-tick-string}` |
| Code-span ampersands and angle brackets are automatically encoded. | `span-code/{html-tag,entities-are-literal}`, `escaping/code-span` |
| Images resemble links and support inline and reference forms. | `image/{inline,reference}` |
| Inline images require bang, bracketed alt text, parenthesized path and optional title. | `image/{inline,double-quote-title,single-quote-title,no-bang-is-link}` |
| Image references use the same definitions as links. | `image/reference`, `reference/{double-quote-title,single-quote-title,parenthesis-title,angle-url}` |
| Markdown does not specify image dimensions; native img tags can. | `image/inline` (no dimensions), `html/native-link-and-image` (explicit width/height) |

### Automatic links and backslash escapes

| Page claim | Cases |
|---|---|
| Angle-bracketed URLs and email addresses become links with their own text as label. | `autolink/{url,email,bare-url-not-linked,bare-email-not-linked}` |
| Email output remains a clickable mailto link. | `autolink/email`, `markdown_syntax_raw_fields` |
| Email output uses randomized decimal/hex obfuscation. | Renderer exception below; not implemented or claimed |
| Backslashes produce literal characters instead of Markdown formatting. | `emphasis/escaped-delimiters`, all `backslash/*` |
| Every published escapable character works: backslash, backtick, star, underscore, both braces/brackets/parentheses, hash, plus, minus, dot, bang. | `backslash/{backslash,backtick,star,underscore,braces,brackets,parentheses,hash,plus,minus,dot,bang}` |
| The original escape set is not CommonMark's all-ASCII-punctuation rule. | `backslash/not-all-punctuation` |

## Exceptions and expectation provenance

The cases were compared with **Markdown.pl 1.0.2b7** as an independent oracle,
ignoring HTML layout whitespace. They are not a byte-exact Perl compatibility
suite. Known differences are deliberate and visible, not automatically blessed:

- **Lazy two-paragraph quotes:** the page's unmarked blank leaves one quote in
  Perl but splits ours into two. The divergence case agrees with the existing
  `block_blockquote_split` test. This remains a gap relative to the page.
- **Block HTML boundaries:** our glued opening block tag remains inline, as
  the page's blank-before restriction implies; Perl recognizes a block anyway.
  We also accept an immediately following paragraph and lightly indented block
  tags, despite the page's blank-after/unindented restrictions. These permissive
  cases are explicitly named divergences.
- **Nested block HTML:** a block ends at its closing tag at the opener's
  indentation or less, following the page's unindented end tag. Perl counts
  nested tags (see `ROADMAP.md`).
- **Single-quoted reference titles:** follow the page, not Perl's rejection.
  The page warns of this bug in 1.0.1; the checked 1.0.2b7 also rejects this probe.
- **Reference split across lines:** `[text]` and `[label]` on consecutive lines
  stay separate references. Perl joins them, but only when the label is defined,
  which the parser does not know (see `ROADMAP.md`).
- **Code tabs:** we preserve a remaining tab after removing the first indent;
  Perl detabs it to four spaces. The page's example uses spaces and does not
  specify a detabbing policy.
- **Untitled images:** we omit the title attribute; Perl emits `title=""`.
- **Email obfuscation:** HTML output is deterministic and unobfuscated. The AST
  retains the bare email; mailto and encoding are renderer choices. A randomized
  byte-string expectation would test neither the parser nor clickability.
- **Escaped greater-than:** `\>` is an escape although the page's list omits
  it. Perl and Gruber's own MarkdownTest suite treat it as one
  (`backslash/greater-than`).
- **HTML presentation whitespace:** retain the existing renderer's block/list
  indentation and its space before br, rather than copying the page's HTML
  layout. These exact bytes are regression expectations, not syntax requirements.

`markdown_syntax_raw_fields` separately checks that entities/ampersands stay raw
in destination fields, references retain labels without parser resolution,
emails remain bare addresses, and Markdown inside code/block HTML stays opaque.
This prevents renderer success from obscuring changes to the parser contract.

## Sentences that cannot be parser assertions

The remaining sentences explain purpose, motivation or workflow, rather than
define syntax: readability/ease of writing; influence from email and other
formats; punctuation looking like its meaning; HTML as publishing versus
Markdown as writing; writers forgetting escaping; code being convenient for
writing about HTML/Markdown; aesthetic preferences for wrapping and indentation;
reference-link source readability, character-count comparisons and prose flow;
image syntax being difficult to make natural; editor/BBEdit instructions; and
whether obfuscation fools spambots or prevents future spam.

Their concrete examples and behavioral consequences are covered above. There
is no meaningful deterministic parser test for taste, editor menus or spam
harvesters. The suggestion to start lazy numbering at 1 and speculation about
future arbitrary list starts are advice/history, not an additional current rule;
`list/arbitrary-numbers` pins the explicitly stated current behavior. The note
that the page itself is Markdown and available at a `.text` URL is website
metadata, not a dialect feature.
