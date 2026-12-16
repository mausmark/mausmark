import assert from "node:assert/strict";
import test from "node:test";
import { normalizeHtml as normalize } from "./html-normalize.mjs";

test("only a separate slash marks a self-closing tag", () => {
  assert.notEqual(normalize("<a href=/docs/>"), normalize("<a href=/docs>"));
  assert.equal(normalize("<a href=/docs/>"), normalize('<a href="/docs/">'));
  assert.equal(normalize("<img src=/docs />"), normalize('<img src="/docs"/>'));
  assert.equal(normalize("<br/>"), normalize("<br />"));
  assert.notEqual(normalize("<a href=/x%5Cy>"), normalize("<a href=/x\\y>"));
});

test("ordinary prose tolerates HTML formatting whitespace and attribute order", () => {
  assert.equal(normalize('\n<P> a\t \nb <A TITLE="a > b" href=x>c</A> </P>\n'),
    normalize('<p>a b <a href="x" title="a &gt; b">c</a></p>'));
  assert.notEqual(normalize('<a title="a  b">'), normalize('<a title="a b">'));
  assert.notEqual(normalize("<p>x</p>y <em>z</em>"), normalize("<p>x</p>y<em>z</em>"));
});

test("non-breaking spaces survive in text, at block boundaries and in attributes", () => {
  assert.notEqual(normalize("<p>a\u00a0b</p>"), normalize("<p>a b</p>"));
  assert.notEqual(normalize("<p>&nbsp;</p>"), normalize("<p></p>"));
  assert.notEqual(normalize("\u00a0<p>x</p>\u00a0"), normalize("<p>x</p>"));
  assert.equal(normalize("<a title=a\u00a0b>"), normalize('<a title="a&nbsp;b">'));
});

test("inline code and preformatted text retain exact whitespace", () => {
  for (const tag of ["code", "pre"]) {
    assert.notEqual(normalize(`<${tag}>a  b</${tag}>`), normalize(`<${tag}>a b</${tag}>`));
  }
  assert.equal(normalize("<pre><code> a\t b\n</code>  </pre>\n"), "<pre><code> a\t b\n</code>  </pre>");
});

test("decode semicolon-terminated references once, including multi-codepoint entities", () => {
  assert.equal(normalize('<a title="&copy;">&forall; &NotEqualTilde; &#x1F600;</a>'),
    normalize('<a title="©">∀ ≂\u0338 😀</a>'));
  assert.equal(normalize("&lt;&gt;&quot;&amp;"), "&lt;&gt;&quot;&amp;");
  assert.notEqual(normalize("&amp;copy;"), normalize("&copy;"));
  assert.equal(normalize("&unknown;"), "&amp;unknown;");
});
