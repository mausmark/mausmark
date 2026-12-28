import {createWebRenderer} from '/web/renderer.js';
import {NodeType as T} from '/web/abi.js';

export async function webCases(test, assert) {
  const input = document.createElement('div');
  input.contentEditable = 'true';
  input.style.whiteSpace = 'pre-wrap';
  const output = document.createElement('div');
  document.body.append(input, output);
  const renderer = await createWebRenderer({input, output, wasmURL: '/npm/dist/mausmark.wasm'});
  const html = source => {
    const parent = document.createElement('div');
    const doc = renderer.parse(source, 'commonmark', 1);
    renderer.build(doc, 0, parent);
    for (const el of parent.querySelectorAll('[data-node-index]')) el.removeAttribute('data-node-index');
    return parent.innerHTML;
  };
  test('web renderer decodes entities and resolves references', () => {
    assert.equal(html('[A &amp; B][id]\n\n[id]: /guide ""'), '<p><a href="/guide" title="">A &amp; B</a></p>');
  });
  test('web renderer builds nested inline HTML', () => {
    assert.equal(html('hello<sup>[link](/guide)</sup>'), '<p>hello<sup><a href="/guide">link</a></sup></p>');
  });
  test('web renderer builds tight lists and chunked code', () => {
    assert.equal(html('- **one**\n- `a\nb`'), '<ul><li><strong>one</strong></li><li><code>a b</code></li></ul>');
  });
  test('web renderer builds tables with aligned, missing and excess cells', () => {
    const parent = document.createElement('div');
    const doc = renderer.parse('| A | B |\n| :--- | ---: |\n| **bold** |\n| x | y | ignored |\n', 'markdown', 0);
    renderer.build(doc, 0, parent);
    for (const el of parent.querySelectorAll('[data-node-index]')) el.removeAttribute('data-node-index');
    assert.equal(parent.innerHTML, '<table><thead><tr><th align="left">A</th><th align="right">B</th></tr></thead><tbody><tr><td align="left"><strong>bold</strong></td><td align="right"></td></tr><tr><td align="left">x</td><td align="right">y</td></tr></tbody></table>');
  });
  test('web demo highlights block syntax, including delimiters with no text nodes', () => {
    const source = '>   猫|β\n>   -|-\n\n[id]: /url\n\n{\n}\n\n\uFEFFend';
    const doc = renderer.parse(source);
    const ranges = renderer.buildRanges(doc);
    const bytes = new TextEncoder().encode(source);
    const actual = [];
    for (let i = 0; i < doc.n; i++) {
      if (![T.TABLE, T.TABLE_ROW, T.REF_DEF, T.CUSTOM].includes(doc.type(i))) continue;
      const start = ranges.rangeOff[i];
      actual.push(new TextDecoder().decode(bytes.subarray(start, start + ranges.rangeLen[i])));
    }
    assert.equal(JSON.stringify(actual), JSON.stringify(['猫|β\n>   -|-', '猫|β', '[id]: /url', '{\n}']));
    input.textContent = source;
    renderer.render();
    assert.equal(input.textContent, source);
    // The last raw chunk retains its newline, but the dropped quote prefix
    // ends the custom block before it. The editor must emit that byte once.
    input.textContent = '> {\n> body\noutside';
    renderer.render();
    assert.equal(input.textContent, '> {\n> body\noutside');
  });
  test('web demo update rebuilds source spans and preserves caret', () => {
    input.textContent = '# Heading\n\n**Hello** world';
    input.focus();
    const range = document.createRange();
    range.setStart(input.firstChild, 4);
    range.collapse(true);
    getSelection().removeAllRanges();
    getSelection().addRange(range);
    renderer.render();
    assert.equal(output.textContent, 'HeadingHello world');
    assert.equal(input.textContent, '# Heading\n\n**Hello** world');
    assert.equal(input.querySelectorAll('span').length > 0, true);
    const caret = getSelection().getRangeAt(0).cloneRange();
    caret.selectNodeContents(input);
    caret.setEnd(getSelection().anchorNode, getSelection().anchorOffset);
    assert.equal(caret.toString().length, 4);
  });
  input.remove();
  output.remove();
}
