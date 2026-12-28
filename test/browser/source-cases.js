import {Dialect, NodeType} from '../../npm/dist/abi.js';

// Shared by node:test and the browser harness; expectations do not depend on a
// particular decoder implementation.
export function sourceCases(test, assert, parser) {
  function first(doc, type) {
    for (let index = 0; index < doc.nodeCount; index++) {
      if (doc.type(index) === type) return index;
    }
    throw new Error(`missing node type ${type}`);
  }

  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    test(`code text preserves interior U+FEFF (dialect ${dialect})`, () => {
      const doc = parser.parse('`\uFEFFcode`', dialect);
      const code = first(doc, NodeType.CODE_SPAN);
      assert.equal(doc.joinedText(code), '\uFEFFcode');
      assert.equal(doc.text([...doc.children(code)][0]), '\uFEFFcode');
    });

    test(`raw link fields preserve interior U+FEFF (dialect ${dialect})`, () => {
      const doc = parser.parse('[x](\uFEFF/url "\uFEFFtitle")', dialect);
      const fields = doc.link(first(doc, NodeType.LINK));
      assert.equal(fields.url, '\uFEFF/url');
      assert.equal(fields.title, '\uFEFFtitle');
    });
  }

  test('brace interiors preserve U+FEFF', () => {
    const doc = parser.parse('{\uFEFFtext}');
    assert.equal(doc.text(first(doc, NodeType.BRACE_SPAN)), '\uFEFFtext');
  });

  test('text preserves U+FEFF at a chunk seam', () => {
    const source = 'a'.repeat(65535) + '\uFEFFtail';
    const doc = parser.parse(source);
    assert.equal(doc.joinedText(first(doc, NodeType.PARAGRAPH)), source);
  });
}
