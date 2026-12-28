import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';
import { execFileSync } from 'node:child_process';
import { runInNewContext } from 'node:vm';
import {
  ABI_VERSION, Dialect, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ParseMode, ReferenceStyle, createParser,
} from '../dist/node.js';
import * as demoABI from '../../web/abi.js';
import { referenceTable } from '../../web/refs.js';

const parser = await createParser();

test('CommonMark hard breaks have the same payload and structure across LF and CRLF', () => {
  const trace = source => {
    const doc = parser.parse(source, ParseMode.COMMONMARK | ParseMode.NO_TABLE);
    return Array.from({length: doc.nodeCount}, (_, i) => [doc.type(i), doc.text(i)]);
  };
  for (const marker of ['\\', '  ']) {
    for (const [before, after] of [['a', 'b'], ['> a', '> b']]) {
      const lf = trace(before + marker + '\n' + after);
      assert.ok(lf.some(([type]) => type === NodeType.HARD_BREAK));
      assert.deepEqual(trace(before + marker + '\r\n' + after), lf);
    }
  }
  for (const source of ['a\\\\\r\nb', 'a\\\r\n', 'a \r\nb', '`a\\\r\nb`']) {
    assert.ok(!trace(source).some(([type]) => type === NodeType.HARD_BREAK));
  }
});

test('packed package includes the JavaScript guide, example, module and notices', async () => {
  const report = JSON.parse(execFileSync('npm', ['pack', '--dry-run', '--ignore-scripts', '--json'], {
    cwd: new URL('../', import.meta.url), encoding: 'utf8',
  }));
  // npm <=11 reports an array; npm 12 reports an object keyed by package name.
  const [artifact] = Array.isArray(report) ? report : Object.values(report);
  for (const path of ['README.md', 'dom-example.js', 'dist/mausmark.wasm', 'LICENSE', 'RELEASE-NOTES.md']) {
    assert.ok(artifact.files.some(file => file.path === path), path);
  }
  const guide = await readFile(new URL('../README.md', import.meta.url), 'utf8');
  assert.match(guide, /npm install mausmark/);
  assert.ok(artifact.files.some(file => file.path === 'UNICODE-LICENSE.txt'));
  assert.ok(artifact.files.some(file => file.path === 'HTML-LICENSE.txt'));
  assert.ok(artifact.files.some(file => file.path === 'reference-matching.js'));
  const notice = await readFile(new URL('../UNICODE-LICENSE.txt', import.meta.url), 'utf8');
  assert.match(notice, /UNICODE LICENSE V3/);
  assert.match(notice, /Copyright © 1991-2026 Unicode, Inc\./);
  const htmlNotice = await readFile(new URL('../HTML-LICENSE.txt', import.meta.url), 'utf8');
  assert.match(htmlNotice, /Copyright © WHATWG/);
  assert.match(htmlNotice, /BSD 3-Clause License/);
});

function first(document, type) {
  for (let index = 0; index < document.nodeCount; index += 1) {
    if (document.type(index) === type) return index;
  }
  throw new Error(`missing node type ${type}`);
}

test('list ranges cover syntax independently of the start-number payload', () => {
  const prefix = 'é\n\n> ';
  const raw = '003) ' + '猫'.repeat(24000);
  const doc = parser.parse(prefix + raw + '\r\n\r\nnext', Dialect.COMMONMARK);
  const list = first(doc, NodeType.LIST);
  const start = Buffer.byteLength(prefix);
  assert.deepEqual(doc.blockRange(list), {start, end: start + Buffer.byteLength(raw)});
  assert.equal(doc.offset(list), start);
  assert.equal(doc.text(list), '003');
  assert.equal(doc.flags(list), ListFlags.ORDERED);
  assert.equal(doc.blockRange(0), undefined);
  for (const [tail, end] of [['> next', 10], ['- next', 10], ['# next', 9], ['* * *', 9]]) {
    const d = parser.parse('003. ```\n\n' + tail, Dialect.COMMONMARK);
    assert.deepEqual(d.blockRange(first(d, NodeType.LIST)), {start: 0, end});
  }
  // Keep spaces on the last content line; discard trailing whitespace-only
  // lines unless the fenced body owns them.
  for (const [body, extent] of [
    ['1. x  \r\n \t\r\n\r\n', '1. x  '],
    ['1. ```\r\n   x\r\n \t\r\n', '1. ```\r\n   x\r\n \t'],
  ]) {
    const d = parser.parse(body + '# next', Dialect.COMMONMARK);
    assert.deepEqual(d.blockRange(first(d, NodeType.LIST)), {start: 0, end: extent.length});
  }
  const md = parser.parse('é\n\n003. x');
  const i = first(md, NodeType.LIST);
  assert.deepEqual(md.blockRange(i), {start: 4, end: 10});
  assert.equal(md.offset(i), 0);
  assert.equal(md.text(i), '');
});

test('block ranges include heading and break markers but exclude the line ending', () => {
  const source = 'é\n\n>  ## 猫 ##  \r\n\nA\nB\n===\n\n  * * *  \n';
  const bytes = Buffer.from(source);
  const doc = parser.parse(source, Dialect.COMMONMARK);
  const spans = [];
  for (let i = 0; i < doc.nodeCount; i++) {
    const range = doc.blockRange(i);
    if (!range) continue;
    spans.push(bytes.subarray(range.start, range.end).toString());
    assert.equal(doc.text(i), '');
    assert.equal(doc.offset(i), 0);
    assert.equal(doc.length(i), 0);
  }
  assert.deepEqual(spans, ['é', '>  ## 猫 ##  ', '## 猫 ##  ', 'A\nB\n===', '* * *  ']);
});

test('paragraph ranges slice physical source through wraps and container prefixes', () => {
  for (const mode of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const [source, expected] of [
      ['  猫\nsecond\nthird  \n\nnext', ['猫\nsecond\nthird  ', 'next']],
      ['> - café\r\n>   continued\r\nlazy\r\n\r\nafter', ['café\r\n>   continued\r\nlazy', 'after']],
      ['x'.repeat(70000) + '\n\n', ['x'.repeat(70000)]],
    ]) {
      const doc = parser.parse(source, mode);
      const bytes = Buffer.from(source);
      const slices = [];
      for (let i = 0; i < doc.nodeCount; i++) {
        if (doc.type(i) !== NodeType.PARAGRAPH) continue;
        const {start, end} = doc.blockRange(i);
        slices.push(bytes.subarray(start, end).toString());
        assert.equal(doc.text(i), '');
      }
      assert.deepEqual(slices, expected);
    }
  }
});

test('list item extents include markers and nested content but exclude sibling separators', () => {
  for (const [source, expected] of [
    ['> 003)\r\n> 004) 猫', ['003)', '004) 猫']],
    ['- outer\n  - inner\n- sibling', ['- outer\n  - inner', '- inner', '- sibling']],
    ['- - x  \r\n \t\r\n\r\n', ['- - x  ', '- x  ']],
    ['- - ```\r\n    x\r\n    \r\n# next', ['- - ```\r\n    x\r\n    ', '- ```\r\n    x\r\n    ']],
    ['- one  \r\n \t\r\n- two\n\nnext', ['- one  ', '- two']],
  ]) {
    const doc = parser.parse(source, Dialect.COMMONMARK);
    const bytes = Buffer.from(source);
    const items = [];
    for (let i = 0; i < doc.nodeCount; i++) {
      if (doc.type(i) !== NodeType.LIST_ITEM) continue;
      const {start, end} = doc.blockRange(i);
      items.push(bytes.subarray(start, end).toString());
      assert.equal(doc.text(i), '');
    }
    assert.deepEqual(items, expected);
  }
});

test('blockquote ranges start at their own markers and stop at the last owned line', () => {
  const prefix = '猫\n\n';
  for (const mode of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const [body, expected] of [
      ['  > quoted\ncontinued\n\noutside', ['> quoted\ncontinued']],
      ['> > inner\r\n>   \r\n\r\n', ['> > inner\r\n>   ', '> inner']],
      ['>\ttext\r\n', ['>\ttext']],
      ['>', ['>']],
      ['> >\r\n', ['> >', '>']],
      ['> -  \r\n', ['> -  ']],
      ['- > ```\n  > x\n\noutside', ['> ```\n  > x']],
    ]) {
      const doc = parser.parse(prefix + body, mode);
      const ranges = [];
      for (let i = 0; i < doc.nodeCount; i++) {
        if (doc.type(i) !== NodeType.BLOCKQUOTE) continue;
        ranges.push(doc.blockRange(i));
        assert.equal(doc.offset(i), 0);
        assert.equal(doc.length(i), 0);
        assert.equal(doc.text(i), '');
      }
      let marker = -1;
      assert.deepEqual(ranges, expected.map(slice => {
        marker = body.indexOf(slice, marker + 1);
        assert.notEqual(marker, -1);
        const start = Buffer.byteLength(prefix + body.slice(0, marker));
        return {start, end: start + Buffer.byteLength(slice)};
      }));
    }
  }
});

test('code ranges cover syntax independently of code text and fence info', () => {
  const prefix = '猫\n\n';
  const cases = [
    ['  ~~~~js extra\r\n  β\r\n   ~~~~~ \t\r\n', '~~~~js extra\r\n  β\r\n   ~~~~~ \t', 'β', 'js extra'],
    ['```\n```', '```\n```', '', ''],
    ['````\n```\n~~~~\n````x\n    ````\n````\n', '````\n```\n~~~~\n````x\n    ````\n````', '```\n~~~~\n````x\n    ````', ''],
    ['```js\nx\n\n', '```js\nx\n\n', 'x\n', 'js'],
    ['> ```\n> x\noutside', '```\n> x', 'x', ''],
    ['- ```\n  x\n- next', '```\n  x', 'x', ''],
    ['> ```\n> x\n', '```\n> x', 'x', ''],
    ['>\t\tfoo\n', '\tfoo', '  foo', null],
    ['    one\n\n    two  \r\n    \r\n\nend', '    one\n\n    two  ', 'one\n\ntwo  ', null],
    ['\tend', '\tend', 'end', null],
  ];
  for (const [body, syntax, payload, info] of cases) {
    const source = prefix + body;
    const modes = info === null && !body.startsWith('>') ? [Dialect.MARKDOWN, Dialect.COMMONMARK] : [Dialect.COMMONMARK];
    for (const mode of modes) {
      const doc = parser.parse(source, mode);
      const code = first(doc, NodeType.CODE_BLOCK);
      const start = Buffer.byteLength(source.slice(0, source.indexOf(syntax)));
      assert.deepEqual(doc.blockRange(code), {start, end: start + Buffer.byteLength(syntax)});
      assert.deepEqual([doc.offset(code), doc.length(code), doc.text(code)], [0, 0, '']);
      assert.equal(doc.joinedText(code), payload);
      if (info) assert.equal(doc.text(first(doc, NodeType.LABEL)), info);
    }
  }
});

test('HTML block ranges cover physical syntax without changing raw text slices', () => {
  const prefix = '猫\n\n';
  const wide = '<div>' + 'é'.repeat(35000) + '</div>';
  for (const [mode, body, syntax, own, joined] of [
    [Dialect.MARKDOWN, '   <div>猫</div>\r\nnext', '   <div>猫</div>', '<div>猫</div>'],
    [Dialect.MARKDOWN, '<!--open\n\n', '<!--open\n', '', '<!--open\n'],
    [Dialect.COMMONMARK, '   <div>猫</div>\r\n\r\nnext', '   <div>猫</div>', '   <div>猫</div>'],
    [Dialect.COMMONMARK, '<!--open\r\n\r\n', '<!--open\r\n\r\n', '', '<!--open\n\n'],
    [Dialect.COMMONMARK, '  <pre>\nx</STYLE> tail  \nnext', '  <pre>\nx</STYLE> tail  ', '', '  <pre>\nx</STYLE> tail  '],
    [Dialect.COMMONMARK, '>   <div>\r\n> β\r\n\r\noutside', '  <div>\r\n> β', '', '  <div>\nβ'],
    [Dialect.COMMONMARK, '<style>\r\nx\r\n', '<style>\r\nx\r\n', '', '<style>\nx'],
    [Dialect.COMMONMARK, '- <!--open\n  x\n', '<!--open\n  x\n', '', '<!--open\nx'],
    [Dialect.COMMONMARK, '> <!--open\n>\nnext', '<!--open\n>', '', '<!--open\n\n'],
    [Dialect.COMMONMARK, '- <?pi?>\n- next', '<?pi?>', '', '<?pi?>'],
    [Dialect.MARKDOWN, wide, wide, wide],
  ]) {
    const doc = parser.parse(prefix + body, mode);
    const i = first(doc, NodeType.HTML_BLOCK);
    const start = Buffer.byteLength(prefix + body.slice(0, body.indexOf(syntax)));
    assert.deepEqual(doc.blockRange(i), {start, end: start + Buffer.byteLength(syntax)});
    assert.equal(doc.text(i), own);
    assert.equal(doc.length(i), Buffer.byteLength(own));
    assert.equal(doc.offset(i), own ? Buffer.byteLength(prefix + body.slice(0, body.indexOf(own))) : 0);
    assert.equal(doc.joinedText(i), joined ?? own);
    assert.equal(doc.flags(i), 0);
    assert.equal(doc.subtreeEnd(i) === i + 1, !!own);
  }
});

test('custom block ranges follow the braces, container boundary, or EOF', () => {
  const prefix = '猫\n\n';
  for (const [body, syntax, content] of [
    ['{\n}', '{\n}', ''],
    ['{ \t\nβ\n   } \t\nnext', '{ \t\nβ\n   } \t', 'β'],
    ['> {\n> α\nnext', '{\n> α', 'α'],
    ['> {\n> x\n', '{\n> x', 'x'],
    ['- {\n  x\n  }\n- after', '{\n  x\n  }', 'x'],
    ['{\nx\n', '{\nx\n', 'x'],
    ['{\r\nx\r\n}\r\nnext', '{\r\nx\r\n}', 'x'],
  ]) {
    const doc = parser.parse(prefix + body, Dialect.MARKDOWN);
    const i = first(doc, NodeType.CUSTOM);
    const start = Buffer.byteLength(prefix + body.slice(0, body.indexOf('{')));
    assert.deepEqual(doc.blockRange(i), {start, end: start + Buffer.byteLength(syntax)});
    assert.equal(doc.text(i), '');
    assert.equal(doc.offset(i), 0);
    assert.equal(doc.length(i), 0);
    assert.equal(doc.joinedText(i), content);
  }
});

test('reference definition and group ranges cover physical syntax in UTF-8 bytes', () => {
  const prefix = '猫\n\n';
  for (const [mode, body, groups] of [
    ...[Dialect.MARKDOWN, Dialect.COMMONMARK].map(mode => [mode,
      '  [α]: <x>  \n [β]: /u\n  ""  \n\n [α]: /again',
      [['[α]: <x>  ', '[β]: /u\n  ""  '], ['[α]: /again']]]),
    [Dialect.MARKDOWN, '> [a]: /a\n> "title"\n> [b]: /b\nnext',
      [['[a]: /a\n> "title"', '[b]: /b']]],
    [Dialect.COMMONMARK, '> [a\n> b]:\n> /dest\n> "t\n> u"  \n> [c]: <>\nnext',
      [['[a\n> b]:\n> /dest\n> "t\n> u"  ', '[c]: <>']]],
    [Dialect.COMMONMARK, '> [a]:\nout\n', [['[a]:\nout']]],
    [Dialect.COMMONMARK, '[x]: /a\n"unterminated\nnext', [['[x]: /a']]],
    [Dialect.MARKDOWN, '[]: /a\r\n[b]: /b\r\n', [['[]: /a', '[b]: /b']]],
  ]) {
    const bytes = Buffer.from(prefix + body), doc = parser.parse(prefix + body, mode);
    const expected = [];
    let cursor = 0;
    for (const group of groups) {
      const children = group.map(syntax => {
        const start = bytes.indexOf(syntax, cursor);
        assert.notEqual(start, -1);
        cursor = start + Buffer.byteLength(syntax);
        return [NodeType.REF_DEF, {start, end: cursor}];
      });
      expected.push([NodeType.REF_DEFS, {start: children[0][1].start, end: cursor}], ...children);
    }
    const actual = [];
    for (let i = 0; i < doc.nodeCount; i++) {
      if (![NodeType.REF_DEFS, NodeType.REF_DEF].includes(doc.type(i))) continue;
      actual.push([doc.type(i), doc.blockRange(i)]);
      assert.equal(doc.offset(i), 0);
      assert.equal(doc.length(i), 0);
      assert.equal(doc.text(i), '');
    }
    assert.deepEqual(actual, expected);
  }
});

test('table and row ranges include physical pipes; only the table owns its divider', () => {
  const prefix = '猫\n\n';
  const long = 'é'.repeat(35000) + '|z';
  // [source, table syntax, row syntax in physical order]
  const fixtures = [
    ['   | a | b | \t\n  | :- | -: |  \t\n', '| a | b | \t\n  | :- | -: |  \t', ['| a | b | \t']],
    ['>  a | b \n> - | -\n>   | β | \t\r\n> next', 'a | b \n> - | -\n>   | β | \t', ['a | b ', '| β | \t']],
    ['- a | b\n  - | -\n  x | y\n', 'a | b\n  - | -\n  x | y', ['a | b', 'x | y']],
    ['a\\|x|b\r\n-|-\n||x|y\n# end | here', 'a\\|x|b\r\n-|-\n||x|y', ['a\\|x|b', '||x|y']],
    ['one\n|-|\n|\n', 'one\n|-|\n|', ['one', '|']],
    ['a|b\n-|-\n' + long, 'a|b\n-|-\n' + long, ['a|b', long]],
  ];
  for (const mode of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const [source, syntax, rows] of fixtures) {
      const bytes = Buffer.from(prefix + source);
      const doc = parser.parse(prefix + source, mode);
      const table = first(doc, NodeType.TABLE);
      const start = bytes.indexOf(syntax);
      assert.deepEqual(doc.blockRange(table), {start, end: start + Buffer.byteLength(syntax)});
      let cursor = start, n = 0;
      for (let i = table; i < doc.subtreeEnd(table); i++) {
        if (doc.type(i) !== NodeType.TABLE_ROW && i !== table) continue;
        assert.equal(doc.text(i), '');
        assert.equal(doc.offset(i), 0);
        assert.equal(doc.length(i), 0);
        if (i === table) continue;
        const row = rows[n++];
        const at = bytes.indexOf(row, cursor);
        cursor = at + Buffer.byteLength(row);
        assert.deepEqual(doc.blockRange(i), {start: at, end: cursor});
        // After the header, skip the physical delimiter, even for a lone-pipe body.
        if (n === 1) cursor = bytes.indexOf(10, bytes.indexOf(10, cursor) + 1) + 1;
      }
      assert.equal(n, rows.length);
    }
  }
});

test('cell ranges cover trimmed source bytes, including inline syntax', () => {
  const source = '|  *猫* | b |\r\n| - | - |\r\n| a\\|b |\t |';
  const bytes = Buffer.from(source);
  for (const mode of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    const doc = parser.parse(source, mode);
    const table = first(doc, NodeType.TABLE);
    const cells = [...doc.children(table)].flatMap(row => [...doc.children(row)]);
    const expected = ['*猫*', 'b', 'a\\|b', ''];
    assert.equal(cells.length, expected.length);
    for (const [i, cell] of cells.entries()) {
      const start = expected[i] ? bytes.indexOf(expected[i]) : bytes.length - 1;
      assert.deepEqual(doc.blockRange(cell), {start, end: start + Buffer.byteLength(expected[i])});
      assert.equal(doc.text(cell), '');
    }
  }
});

test('LF and CRLF preserve block boundaries and raw HTML indentation', () => {
  for (const nl of ['\n', '\r\n']) {
    for (const [mode, lines, type] of [
      [Dialect.COMMONMARK, ['  <!-- note -->'], NodeType.HTML_BLOCK],
      [Dialect.COMMONMARK, ['   <!--', '', 'body', '-->'], NodeType.HTML_BLOCK],
      [Dialect.COMMONMARK, ['  <?work?>'], NodeType.HTML_BLOCK],
      ...[Dialect.COMMONMARK, Dialect.MARKDOWN].flatMap(mode => [
        [mode, ['a', '===  '], NodeType.HEADING],
        [mode, ['|a|b|', '-|-', '|x|y|'], NodeType.TABLE],
      ]),
    ]) {
      const block = lines.join(nl);
      const doc = parser.parse(block + nl + '# next', mode);
      const roots = [...doc.children(0)];
      assert.deepEqual(roots.map(i => doc.type(i)), [type, NodeType.HEADING]);
      assert.deepEqual(doc.blockRange(roots[0]), {start: 0, end: block.length});
      if (type === NodeType.HEADING) assert.equal(doc.joinedText(roots[0]), 'a');
      if (type === NodeType.TABLE) {
        assert.deepEqual([...doc.children(roots[0])].map(row =>
          [...doc.children(row)].map(cell => doc.joinedText(cell))), [['a', 'b'], ['x', 'y']]);
      }
      if (type === NodeType.HTML_BLOCK) assert.equal(doc.joinedText(roots[0]), lines.join('\n'));
    }
  }
});

test('public constants expose the C wire values', () => {
  assert.equal(NodeType.DOC, 0);
  assert.equal(NodeType.HTML_BLOCK, 7);
  assert.equal(NodeType.LITERAL_TEXT, 20);
  assert.equal(NodeType.LABEL, 24);
  assert.equal(NodeType.HEADING, 2);
  assert.equal(NODE_SIZE, 16);
  assert.deepEqual(NodeLayout, { TYPE: 0, LEVEL: 1, FLAGS: 2, SUBTREE_END: 4, OFFSET: 8, LENGTH: 12, BLOCK_END: 12 });
  assert.equal(NodeType.BRACE_SPAN, 25);
  assert.equal(NodeType.TABLE, 26);
  assert.equal(NodeType.TABLE_ROW, 27);
  assert.equal(NodeType.TABLE_CELL, 28);
  assert.equal(NodeType.WIKILINK, 29);
  assert.equal(NodeType.MATH, 30);
  assert.equal(NodeType.MATH_BLOCK, 31);
  assert.equal(NODE_TYPE_MAX, NodeType.MATH_BLOCK);
  assert.equal(ABI_VERSION, 10);
  assert.equal(ReferenceStyle.AUTOLINK_EMAIL, 4);
  assert.equal(ReferenceStyle.AUTOLINK_URI, 5);
  assert.equal(Join.NL, 2);
  assert.equal(ListFlags.ORDERED, 1);
  assert.equal(ListFlags.LOOSE, 2);
  assert.ok(Object.isFrozen(NodeType));
  assert.deepEqual(demoABI.NodeType, NodeType);
  assert.deepEqual(demoABI.ReferenceStyle, ReferenceStyle);
  assert.deepEqual(demoABI.NodeLayout, NodeLayout);
  assert.equal(demoABI.ABI_VERSION, ABI_VERSION);
});

test('NO_TABLE disables tables without changing the input dialect', () => {
  const source = 'a | b\n--- | ---\nx | y\n\n~~~\ncode\n~~~';
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const flag of [0, ParseMode.NO_TABLE]) {
      const doc = parser.parse(source, dialect | flag);
      const blocks = [...doc.children(0)].map(i => doc.type(i));
      assert.deepEqual(blocks, [
        flag ? NodeType.PARAGRAPH : NodeType.TABLE,
        dialect === Dialect.COMMONMARK ? NodeType.CODE_BLOCK : NodeType.PARAGRAPH,
      ]);
    }
  }
});

test('WIKILINK exposes target, display children and raw interior in both dialects', () => {
  const source = '[[Note]] ![[a.png|one *two*]] [[x|]] [[é b|&amp;]]';
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    const off = parser.parse(source, dialect);
    assert.ok(!Array.from({length: off.nodeCount}, (_, i) => off.type(i)).includes(NodeType.WIKILINK));
    const doc = parser.parse(source, dialect | ParseMode.WIKILINK);
    const links = [...doc.children(1)].filter(i => doc.type(i) === NodeType.WIKILINK);
    assert.deepEqual(links.map(i => doc.text(i)), ['Note', 'a.png|one *two*', 'x|', 'é b|&amp;']);
    assert.deepEqual(links.map(i => doc.link(i).url), ['Note', 'a.png', 'x', 'é b']);
    assert.deepEqual(links.map(i => doc.level(i)), [0, 1, 0, 0]);
    assert.deepEqual(links.map(i => doc.link(i).style), Array(4).fill(ReferenceStyle.INLINE));
    assert.deepEqual(links.map(i => [...doc.children(i)].map(c => doc.type(c))),
      [[NodeType.LITERAL_TEXT], [NodeType.TEXT, NodeType.EMPH], [], [NodeType.TEXT]]);
  }
});

test('MATH exposes its untouched source in both dialects', () => {
  const source = '> $a_1 *\n> b\\$$ and $$ \\frac{x}{y} $$ \\$ $5 $10';
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    const all = doc => Array.from({length: doc.nodeCount}, (_, i) => i).filter(i => doc.type(i) === NodeType.MATH);
    assert.deepEqual(all(parser.parse(source, dialect)), []);
    const doc = parser.parse(source, dialect | ParseMode.MATH);
    assert.deepEqual(all(doc).map(i => [doc.level(i), doc.joinedText(i)]), [[0, 'a_1 *\nb\\$'], [1, ' \\frac{x}{y} ']]);
  }
});

test('MATH_BLOCK exposes its lines and source range in both dialects', () => {
  const block = '$$\r\n> a\r\n>\r\n>   - b\r\n> $$';
  const source = `> é\n> ${block}\n\n`;
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    const doc = parser.parse(source, dialect | ParseMode.MATH);
    const i = first(doc, NodeType.MATH_BLOCK);
    assert.equal(doc.joinedText(i), 'a\n\n  - b');
    const start = Buffer.from(source).indexOf('$$');
    assert.deepEqual(doc.blockRange(i), {start, end: start + block.length});
    const line = parser.parse('$$ x $$', dialect | ParseMode.MATH);
    assert.equal(line.joinedText(first(line, NodeType.MATH_BLOCK)), ' x ');
  }
});

test('parse rejects a mode that is not ParseMode flags', () => {
  for (const mode of ['cm', 'commonmark', 1.5, -1, 16, NaN, null]) {
    assert.throws(() => parser.parse('a', mode), TypeError, String(mode));
  }
  assert.equal(parser.parse('a', ParseMode.COMMONMARK | ParseMode.NO_TABLE).type(0), NodeType.DOC);
  assert.equal(parser.parse('a', undefined).type(0), NodeType.DOC);
});

test('parses and traverses a Unicode document', () => {
  const document = parser.parse('# hello\n\nGrüße, 世界');
  assert.equal(document.type(0), NodeType.DOC);
  assert.equal([...document.children(0)].length, 2);
  const text = first(document, NodeType.TEXT);
  assert.equal(document.text(text), 'hello');
  assert.equal(document.level(first(document, NodeType.HEADING)), 1);
  assert.ok([...document.children(0)].every(index => document.subtreeEnd(index) > index));
  assert.ok([...Array(document.nodeCount).keys()].some(index => document.text(index).includes('世界')));
});

test('rich brace spans expose both owned inline children and exact raw interiors', () => {
  const source = 'hello {my **dudes** and} buy';
  const doc = parser.parse(source);
  const span = first(doc, NodeType.BRACE_SPAN);
  assert.equal(doc.text(span), 'my **dudes** and');
  assert.equal(doc.offset(span), 7);
  assert.equal(doc.length(span), 16);
  const children = [...doc.children(span)];
  assert.deepEqual(children.map(i => doc.type(i)), [NodeType.TEXT, NodeType.STRONG, NodeType.TEXT]);
  assert.equal(doc.text(children[0]), 'my ');
  assert.equal(doc.text([...doc.children(children[1])][0]), 'dudes');
  assert.equal(doc.text(children[2]), ' and');
  assert.deepEqual([...doc.children(1)].map(i => doc.type(i)), [NodeType.TEXT, NodeType.BRACE_SPAN, NodeType.TEXT]);

  const nested = parser.parse('{a {**b**} c}');
  const outer = first(nested, NodeType.BRACE_SPAN);
  const inner = [...nested.children(outer)].find(i => nested.type(i) === NodeType.BRACE_SPAN);
  assert.equal(nested.text(outer), 'a {**b**} c');
  assert.equal(nested.text(inner), '**b**');
  assert.deepEqual([...nested.children(inner)].map(i => nested.type(i)), [NodeType.STRONG]);
});

test('unresolved reference labels and image descriptions retain raw chunks', () => {
  const label = 'a'.repeat(65534) + '😀tail';
  const alt = '*x* &amp; <b> ' + label;
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    const link = parser.parse(`[x][${label}]`, dialect);
    // CommonMark labels hold at most 999 characters, so there [x] is a shortcut.
    const expected = dialect === Dialect.COMMONMARK ? 'x' : label;
    assert.equal(link.link(first(link, NodeType.LINK)).label, expected);
    assert.equal(link.text(first(link, NodeType.LABEL)), expected);
    const image = parser.parse(`![${alt}][missing]`, dialect);
    assert.equal(image.joinedText(first(image, NodeType.IMAGE)),
      dialect === Dialect.COMMONMARK ? 'x &amp; <b> ' + label : alt);
  }
});

test('brace slices retain whitespace, escapes, entities, UTF-8 offsets and empty positions on copied runs', () => {
  // The multiline link forces the joined-copy path inside a blockquote.
  const source = '> [a\n> b](/u) {  世界 **é** \\} &amp; `}` {n}  } {} tail\n';
  const doc = parser.parse(source);
  const bytes = Buffer.from(source);
  const spans = Array.from({length: doc.nodeCount}, (_, i) => i).filter(i => doc.type(i) === NodeType.BRACE_SPAN);
  assert.equal(spans.length, 3);
  assert.equal(doc.text(spans[0]), '  世界 **é** \\} &amp; `}` {n}  ');
  assert.equal(doc.text(spans[1]), 'n');
  assert.equal(doc.text(spans[2]), '');
  assert.equal(doc.offset(spans[2]), bytes.indexOf('{}') + 1);
  assert.equal(doc.length(spans[2]), 0);
  assert.deepEqual([...doc.children(spans[2])], []);
  for (const span of spans) {
    const start = doc.offset(span), end = start + doc.length(span);
    assert.equal(bytes[start - 1], 123);
    assert.equal(bytes[end], 125);
    assert.equal(bytes.subarray(start, end).toString(), doc.text(span));
    for (let child = span + 1; child < doc.subtreeEnd(span); child++) {
      if (!doc.length(child)) continue;
      assert.ok(doc.offset(child) >= start);
      assert.ok(doc.offset(child) + doc.length(child) <= end);
    }
  }
  assert.equal([...doc.children(spans[0])].map(i => doc.type(i)).includes(NodeType.CODE_SPAN), true);
});

test('brace ownership contains formatting and inherits link restrictions', () => {
  for (const source of ['{a **b} c**', '**a {b** c}']) {
    assert.throws(() => first(parser.parse(source), NodeType.STRONG), /missing node type/);
  }
  const wrapped = parser.parse('**a {b} c**');
  assert.ok([...wrapped.children(first(wrapped, NodeType.STRONG))].some(i => wrapped.type(i) === NodeType.BRACE_SPAN));
  const unfinished = parser.parse('{a {**b**}');
  assert.equal(unfinished.text(first(unfinished, NodeType.BRACE_SPAN)), '**b**');
  for (const source of ['[a {[b](/v)}](/u)', '[a {![x](/v)}](/u)']) {
    const doc = parser.parse(source);
    const links = Array.from({length: doc.nodeCount}, (_, i) => i).filter(i => doc.type(i) === NodeType.LINK);
    assert.equal(links.length, 1);
    assert.equal(doc.link(links[0]).url, '/u');
    if (source.includes('!')) assert.equal(doc.link(first(doc, NodeType.IMAGE)).url, '/v');
  }
});

test('brace recognition respects inline tokens, dialect, line and slice limits', () => {
  for (const source of ['\\{x\\}', '`{x}`', '{a\nb}', '> {a\n> b}', '{' + 'a'.repeat(65536) + '}']) {
    assert.throws(() => first(parser.parse(source), NodeType.BRACE_SPAN), /missing node type/);
  }
  const atCap = parser.parse('{' + 'a'.repeat(65535) + '}');
  assert.equal(atCap.length(first(atCap, NodeType.BRACE_SPAN)), 65535);
  const capInLink = parser.parse('[a {x] y' + 'a'.repeat(65531) + '}](/u)');
  assert.equal(capInLink.link(first(capInLink, NodeType.LINK)).url, '/u');
  assert.equal(capInLink.length(first(capInLink, NodeType.BRACE_SPAN)), 65535);
  for (let enclosing = 0; enclosing < 32; enclosing++) {
    const atDepth = parser.parse('{'.repeat(enclosing) + '[a {x] y' + '{'.repeat(31 - enclosing) + 'z' +
      '}'.repeat(31 - enclosing) + '}](/u)' + '}'.repeat(enclosing));
    assert.equal(atDepth.link(first(atDepth, NodeType.LINK)).url, '/u');
    assert.equal(Array.from({length: atDepth.nodeCount}, (_, i) => i).filter(i => atDepth.type(i) === NodeType.BRACE_SPAN).length, 32);
  }
  assert.throws(() => first(parser.parse('{**x**}', Dialect.COMMONMARK), NodeType.BRACE_SPAN), /missing node type/);
  for (const source of ['{a `}` b}', '{<span title="}">x</span>}', '{[x](/u/{id} "}")}', '{[x][a}b]}']) {
    const doc = parser.parse(source);
    assert.equal(doc.text(first(doc, NodeType.BRACE_SPAN)), source.slice(1, -1));
  }
  const raw = parser.parse('{\nraw **x**\n}');
  assert.equal(raw.joinedText(first(raw, NodeType.CUSTOM)), 'raw **x**');
  assert.throws(() => first(raw, NodeType.STRONG), /missing node type/);
  // Resource bounds: deep or unfinished input must remain safe in WASM.
  for (const source of ['{'.repeat(1000) + '**x**' + '}'.repeat(1000), '{'.repeat(10000)]) {
    assert.ok(parser.parse(source).nodeCount > 0);
  }
});

test('wide text and code preserve UTF-8 across the former limit', () => {
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const character of ['é', '世', '😀']) {
      const width = new TextEncoder().encode(character).length;
      for (let before = 65535 - width; before <= 65535; before++) {
        const text = 'a'.repeat(before) + character + 'tail';
        for (const [source, type, expected] of [
          [text, NodeType.PARAGRAPH, text],
          ['`' + text + '`', NodeType.CODE_SPAN, text],
          ['    ' + text + '\n', NodeType.CODE_BLOCK, text],
        ]) {
          const doc = parser.parse(source, dialect);
          const index = first(doc, type);
          assert.ok(doc.joinedText(index) === expected, `dialect=${dialect}, type=${type}, width=${width}, before=${before}`);
          for (const child of doc.children(index)) {
            assert.equal(doc.length(child), Buffer.byteLength(expected));
            assert.ok(!doc.text(child).includes('\uFFFD'));
          }
        }
      }
    }
    const text = '😀'.repeat(50000);
    const doc = parser.parse(text, dialect);
    assert.ok(doc.joinedText(first(doc, NodeType.PARAGRAPH)) === text, `wide paragraph, dialect=${dialect}`);
    assert.equal([...doc.children(1)].length, 1);
    const fenced = parser.parse('```\n' + text + '\n```', Dialect.COMMONMARK);
    assert.ok(fenced.joinedText(first(fenced, NodeType.CODE_BLOCK)) === text, 'wide fenced code');
    const html = '<div>' + text + '</div>';
    const raw = parser.parse(html, dialect);
    assert.equal(raw.text(first(raw, NodeType.HTML_BLOCK)), html);
  }
});

test('wide plain cells and physical soft lines retain one record per piece', () => {
  for (const mode of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const length of [65535, 65536, 65537, 200000]) {
      const text = 'a'.repeat(length);
      const table = parser.parse('| head |\n| --- |\n| ' + text + ' |', mode);
      const cell = table.nodeCount - 2;
      assert.equal(table.type(cell), NodeType.TABLE_CELL);
      assert.deepEqual([...table.children(cell)], [cell + 1]);
      assert.equal(table.type(cell + 1), NodeType.TEXT);
      assert.equal(table.text(cell + 1), text);
      const doc = parser.parse(text + '\n' + text, mode);
      const children = [...doc.children(1)];
      assert.deepEqual(children.map(i => [doc.offset(i), doc.length(i), doc.level(i)]),
        [[0, length, Join.NONE], [length + 1, length, Join.NL]]);
    }
  }
});

test('a wide reference title preserves its quoted continuation gap', () => {
  const line = '猫'.repeat(22000);
  const doc = parser.parse('> [r]: /u "' + line + '\n> tail"\n', Dialect.COMMONMARK);
  const title = first(doc, NodeType.TITLE);
  assert.equal(doc.length(title), 0);
  assert.deepEqual([...doc.children(title)].map(i => [doc.offset(i), doc.length(i), doc.level(i)]),
    [[11, 66000, Join.NONE], [66014, 4, Join.NL]]);
  assert.equal(doc.link(first(doc, NodeType.REF_DEF)).title, line + '\ntail');
});

test('exposes current list flags', () => {
  const document = parser.parse('1. one\n2. two');
  const list = first(document, NodeType.LIST);
  assert.equal(document.flags(list) & ListFlags.ORDERED, ListFlags.ORDERED);
  assert.equal(document.flags(list) & ListFlags.LOOSE, 0);
});

test('DOM reference lookup keeps the first definition', () => {
  const definitions = [
    { label: 'Foo', url: '/first', title: '' },
    { label: 'foo', url: '/second', title: '' },
  ];
  const table = referenceTable({
    n: definitions.length,
    type: () => NodeType.REF_DEF,
    link: index => definitions[index],
  });
  assert.equal(table.get('foo').url, '/first');
});

test('joins code chunks and exposes raw link fields', () => {
  const document = parser.parse('`one\ntwo` and [label](/url "title")');
  const code = first(document, NodeType.CODE_SPAN);
  const link = first(document, NodeType.LINK);
  assert.equal(document.joinedText(code), 'one two');
  assert.deepEqual(document.link(link), {
    url: '/url', title: 'title', label: '', style: ReferenceStyle.INLINE,
  });
  assert.equal([...document.children(link)].some(index => document.type(index) === NodeType.URL), false);
});

test('multi-line reference fields retain their logical text and source chunks', () => {
  const document = parser.parse('[Foo\n  bar]: /url "a\nb"\n\n[Foo bar]', Dialect.COMMONMARK);
  const def = first(document, NodeType.REF_DEF);
  assert.deepEqual(document.link(def), {
    url: '/url', title: 'a\nb', label: 'Foo\n  bar', style: ReferenceStyle.INLINE,
  });
  const label = first(document, NodeType.LABEL);
  assert.equal(document.text(label), '');
  assert.equal(document.joinedText(label), 'Foo\n  bar');
  assert.equal([...document.children(label)].length, 2);
});

test('image alt joinedText keeps normalized code-span joins', () => {
  const doc = parser.parse('![`a\nb`](/u)', Dialect.COMMONMARK);
  assert.equal(doc.joinedText(first(doc, NodeType.IMAGE)), 'a b');
});

test('web demo image alt resolves nested references and decodes whole text runs', async () => {
  const page = await readFile(new URL('../../web/renderer.js', import.meta.url), 'utf8');
  const webAlt = page.slice(page.indexOf('function altText(d, i) {'), page.indexOf('// Void elements:'));
  const long = 'a'.repeat(65534);
  for (const [source, want] of [
    ['![[foo]](/u)', '[foo]'],
    ['![[foo][id] ![bar][]](/u)', '[foo][id] ![bar][]'],
    ['![[foo][id] ![bar][]](/u)\n\n[id]: /v\n[bar]: /w', 'foo bar'],
    ['![a ![b [c][id]][img] d](/u)', 'a ![b [c][id]][img] d'],
    ['![a ![b [c][id]][img] d](/u)\n\n[id]: /v\n[img]: /w', 'a b c d'],
    ['![`a\nb`](/u)', 'a b'],
    [`![${long}&copy; \\&amp; \`&copy;\`](/u)`, long + '© &amp; &copy;'],
    ['![&*copy;*](/u)', '&copy;'],
  ]) {
    const doc = parser.parse(source, Dialect.COMMONMARK);
    const d = {
      fieldsEnd(i) { return [...doc.children(i)][0] ?? doc.subtreeEnd(i); },
      skip: i => doc.subtreeEnd(i), type: i => doc.type(i), level: i => doc.level(i),
      off: i => doc.offset(i), len: i => doc.length(i), txt: i => doc.text(i), link: i => doc.link(i),
    };
    const definitionsPresent = source.includes('[id]:');
    const alt = runInNewContext(webAlt + '\naltText(d, image)', {
      d, image: first(doc, NodeType.IMAGE), T: NodeType, REF: ReferenceStyle, Join,
      JOIN: ['', ' ', '\n'],
      semanticText(s) { return s.replace(/&copy;/g, '©').replace(/&amp;/g, '&'); },
      referenceLabelText: s => s,
      resolveLink: () => definitionsPresent ? {} : null,
    });
    assert.equal(alt, want, 'web: ' + source.slice(0, 80));
  }
});

test('image descriptions: literal in Markdown, alt text without markup in CommonMark', () => {
  const deep = (levels) => '!['.repeat(levels) + 'x' + '](/u)'.repeat(levels);
  // CommonMark keeps descriptions nested deeper than 32 literal: with the
  // outer image as level 1, deep(256)'s innermost 224 levels stay source.
  const cases = [
    ['*x* `code` [link](/v)', 'x code link'],
    ['\\&ouml; <b> "x"', '&ouml; <b> "x"'],
    [deep(256), deep(256 - 32)],
  ];
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const [description, altCm] of cases) {
      const doc = parser.parse(`![${description}](/outer)`, dialect);
      const image = first(doc, NodeType.IMAGE);
      assert.equal(doc.link(image).url, '/outer');
      assert.equal(doc.joinedText(image), dialect === Dialect.COMMONMARK ? altCm : description);
      assert.ok([...doc.children(image)].every(i => [NodeType.TEXT, NodeType.LITERAL_TEXT].includes(doc.type(i))));
      assert.equal([...Array(doc.nodeCount).keys()].filter(i => doc.type(i) === NodeType.IMAGE).length, 1);
    }
    const doc = parser.parse('> ![*a\n> b*](/u)\n', dialect);
    assert.equal(doc.joinedText(first(doc, NodeType.IMAGE)), dialect === Dialect.COMMONMARK ? 'a\nb' : '*a\nb*');
  }
});

test('long delimiter runs keep the rule-of-three remainder and literal excess outside emphasis', () => {
  for (const marker of ['*', '_']) {
    for (const length of [31, 32, 33, 255, 256, 257, 258, 512]) {
      for (const close of [1, 2]) {
        const source = 'a.' + marker.repeat(length) + '.b.' + marker.repeat(close) + '.c';
        const blocked = (length + close) % 3 === 0 && !(length % 3 === 0 && close % 3 === 0);
        const doc = parser.parse(source, Dialect.COMMONMARK);
        const emphasis = [...Array(doc.nodeCount).keys()].filter(i =>
          doc.type(i) === NodeType.EMPH || doc.type(i) === NodeType.STRONG);
        assert.equal(emphasis.length, blocked ? 0 : 1);
        if (!blocked) {
          assert.equal(doc.type(emphasis[0]), close === 1 ? NodeType.EMPH : NodeType.STRONG);
          assert.equal(doc.joinedText(emphasis[0]), '.b.');
        }
      }
    }
  }
});

test('copied inline fields retain multiline values and source chunks', () => {
  for (const marker of ['', '!']) {
    const source = `> ${marker}[x](/u "α\n> β")\n`;
    const doc = parser.parse(source, Dialect.COMMONMARK);
    const link = first(doc, marker ? NodeType.IMAGE : NodeType.LINK);
    assert.deepEqual(doc.link(link), {
      url: '/u', title: 'α\nβ', label: '', style: ReferenceStyle.INLINE,
    });
    const title = first(doc, NodeType.TITLE);
    assert.equal(doc.text(title), '');
    assert.deepEqual([...doc.children(title)].map(i => doc.text(i)), ['α', 'β']);
    assert.deepEqual([...doc.children(title)].map(i => doc.level(i)), [Join.NONE, Join.NL]);
    for (const chunk of doc.children(title)) {
      assert.equal(new TextDecoder().decode(new TextEncoder().encode(source).subarray(
        doc.offset(chunk), doc.offset(chunk) + doc.length(chunk))), doc.text(chunk));
    }
  }
  for (const [text, style] of [
    ['[x][a\n> b]', ReferenceStyle.FULL],
    ['[a\n> b][]', ReferenceStyle.COLLAPSED],
    ['[a\n> b]', ReferenceStyle.SHORTCUT],
  ]) {
    const doc = parser.parse(`> ${text}\n>\n> [a b]: /u\n`, Dialect.COMMONMARK);
    const link = first(doc, NodeType.LINK);
    assert.equal(doc.link(link).label, 'a\nb');
    assert.equal(doc.link(link).style, style);
    assert.equal(doc.joinedText(first(doc, NodeType.LABEL)), 'a\nb');
  }
});

test('oversized link and image metadata is complete and UTF-8-safe', () => {
  const title = 'b'.repeat(65534) + '😀tail';
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const url of ['/' + 'a'.repeat(65533) + '😀tail', 'data:image/png;base64,' + 'A'.repeat(100000)]) {
      for (const [marker, type] of [['', NodeType.LINK], ['!', NodeType.IMAGE]]) {
        const doc = parser.parse(`${marker}[x](${url} "${title}")`, dialect);
        const index = first(doc, type);
        const fields = doc.link(index);
        assert.ok(fields.url === url, `complete URL, dialect=${dialect}, type=${type}`);
        assert.ok(fields.title === title, `complete title, dialect=${dialect}, type=${type}`);
        assert.equal([...doc.children(index)].map(i => doc.text(i)).join(''), 'x');
        const urlField = index + 1;
        const titleField = doc.subtreeEnd(urlField);
        assert.equal(doc.type(urlField), NodeType.URL);
        assert.equal(doc.type(titleField), NodeType.TITLE);
        for (const [field, value] of [[urlField, url], [titleField, title]]) {
          assert.equal(doc.text(field), value);
          assert.equal(doc.length(field), Buffer.byteLength(value));
          assert.equal(doc.subtreeEnd(field), field + 1);
        }
      }
      const reference = parser.parse(`[long]: ${url} "${title}"\n\n[x][long]`, dialect);
      const fields = reference.link(first(reference, NodeType.REF_DEF));
      assert.ok(fields.url === url && fields.title === title, `complete reference fields, dialect=${dialect}`);
      for (const suffix of ['', ' ""']) {
        const empty = parser.parse(`[x](${url}${suffix})`, dialect);
        const link = first(empty, NodeType.LINK);
        const next = empty.subtreeEnd(link + 1);
        assert.equal(empty.type(next) === NodeType.TITLE, suffix !== '');
        assert.equal(empty.link(link).title, '');
      }
    }
  }
});

test('escaped CommonMark ampersands keep source-backed text provenance', () => {
  const document = parser.parse('\\&ouml; &ouml;', Dialect.COMMONMARK);
  const raw = first(document, NodeType.LITERAL_TEXT);
  assert.equal(document.text(raw), '&');
  assert.equal(document.offset(raw), 1);
  assert.equal(document.joinedText(1), '&ouml; &ouml;');
  assert.throws(() => first(parser.parse('\\&ouml;'), NodeType.LITERAL_TEXT), /missing node type/);
});

test('documents retain their own source and node table across parses', () => {
  const firstDocument = parser.parse('first document');
  const text = first(firstDocument, NodeType.TEXT);
  parser.parse('second document, which reuses WASM memory');
  assert.equal(firstDocument.text(text), 'first document');
});

test('document accessors reject invalid node indexes', () => {
  const document = parser.parse('x');
  for (const index of [-1, document.nodeCount, 1.5]) {
    assert.throws(() => document.type(index), /out of bounds/);
  }
  assert.throws(() => document.link(0), /not a link/);
});

test('published WASM is AST-only and browser loading uses the same ABI', async () => {
  const bytes = await readFile(new URL('../dist/mausmark.wasm', import.meta.url));
  const {instance} = await WebAssembly.instantiate(bytes, {});
  assert.equal(typeof instance.exports.mm_parse_dom, 'function');
  assert.equal(typeof instance.exports.mm_abi_version, 'function');
  assert.equal(instance.exports.mm_abi_version(), ABI_VERSION);
  assert.equal(instance.exports.mm_to_html, undefined);

  const originalFetch = globalThis.fetch;
  globalThis.fetch = async () => new Response(bytes, {
    headers: {'content-type': 'application/wasm'},
  });
  try {
    const {createParser: createBrowserParser} = await import('../dist/browser.js');
    const browserParser = await createBrowserParser();
    assert.equal(browserParser.parse('browser').text(2), 'browser');
  } finally {
    globalThis.fetch = originalFetch;
  }
});

test('Node and browser text decoding preserve source slices, including U+FEFF', async () => {
  const bytes = await readFile(new URL('../dist/mausmark.wasm', import.meta.url));
  const originalFetch = globalThis.fetch;
  globalThis.fetch = async () => new Response(bytes, {
    headers: {'content-type': 'application/wasm'},
  });
  try {
    const {createParser: createBrowserParser} = await import('../dist/browser.js');
    const browserParser = await createBrowserParser();
    const decoder = new TextDecoder('utf-8', {ignoreBOM: true});
    const sources = [
      '', 'plain ASCII', '\0embedded\0NUL', 'Grüße, 世界 😀', '\uD800 lone \uDC00',
      '\uFEFFheading', '# \uFEFFheading\n\n`\uFEFFcode` and **\uFEFFbold**',
      '[label](\uFEFF/url "\uFEFFtitle")\n\n[\uFEFFref]: /url\n\n[x][\uFEFFref]',
      '{} {\uFEFF} {\uFEFF\uFEFFtext}', '`one\ntwo`',
      'a'.repeat(65534) + '😀tail',
    ];
    for (const source of sources) {
      const sourceBytes = new TextEncoder().encode(source);
      for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
        const nodeDoc = parser.parse(source, dialect);
        const browserDoc = browserParser.parse(source, dialect);
        assert.equal(nodeDoc.nodeCount, browserDoc.nodeCount);
        for (let index = 0; index < nodeDoc.nodeCount; index++) {
          const offset = nodeDoc.offset(index), length = nodeDoc.length(index);
          assert.equal(nodeDoc.text(index), decoder.decode(sourceBytes.subarray(offset, offset + length)));
          for (const method of ['type', 'level', 'flags', 'subtreeEnd', 'offset', 'length', 'text', 'joinedText']) {
            assert.equal(nodeDoc[method](index), browserDoc[method](index), `${method} on node ${index}`);
          }
          assert.deepEqual([...nodeDoc.children(index)], [...browserDoc.children(index)]);
          if ([NodeType.LINK, NodeType.IMAGE, NodeType.REF_DEF].includes(nodeDoc.type(index))) {
            assert.deepEqual(nodeDoc.link(index), browserDoc.link(index));
          }
        }
      }
    }
  } finally {
    globalThis.fetch = originalFetch;
  }
});
