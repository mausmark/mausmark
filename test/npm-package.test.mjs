import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';
import { execFileSync } from 'node:child_process';
import {
  ABI_VERSION, Dialect, Join, ListFlags, NODE_SIZE, NodeLayout, NodeType, ReferenceStyle, createParser,
} from '../dist/node.js';
import * as demoABI from '../web/abi.js';
import { referenceTable } from '../web/refs.js';

const parser = await createParser();

test('packed package includes the Unicode data notice', async () => {
  const report = JSON.parse(execFileSync('npm', ['pack', '--dry-run', '--ignore-scripts', '--json'], {
    cwd: new URL('../', import.meta.url), encoding: 'utf8',
  }));
  // npm <=11 reports an array; npm 12 reports an object keyed by package name.
  const [artifact] = Array.isArray(report) ? report : Object.values(report);
  assert.ok(artifact.files.some(file => file.path === 'UNICODE-LICENSE.txt'));
  const notice = await readFile(new URL('../UNICODE-LICENSE.txt', import.meta.url), 'utf8');
  assert.match(notice, /UNICODE LICENSE V3/);
  assert.match(notice, /Copyright © 1991-2026 Unicode, Inc\./);
});

function first(document, type) {
  for (let index = 0; index < document.nodeCount; index += 1) {
    if (document.type(index) === type) return index;
  }
  throw new Error(`missing node type ${type}`);
}

test('public constants expose the C wire values', () => {
  assert.equal(NodeType.DOC, 0);
  assert.equal(NodeType.HTML_BLOCK, 7);
  assert.equal(NodeType.LITERAL_TEXT, 20);
  assert.equal(NodeType.LABEL, 24);
  assert.equal(NodeType.HEADING, 2);
  assert.equal(NODE_SIZE, 16);
  assert.deepEqual(NodeLayout, { TYPE: 0, LEVEL: 1, FLAGS: 2, SUBTREE_END: 4, OFFSET: 8, LENGTH: 12 });
  assert.equal(ABI_VERSION, 4);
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

test('oversized text and code chunks preserve UTF-8 characters at every cap seam', () => {
  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    for (const character of ['é', '世', '😀']) {
      const width = new TextEncoder().encode(character).length;
      for (let before = 65535 - width; before <= 65535; before++) {
        const text = 'a'.repeat(before) + character + 'tail';
        for (const [source, type, expected] of [
          [text, NodeType.PARAGRAPH, text],
          ['`' + text + '`', NodeType.CODE_SPAN, text],
          ['    ' + text + '\n', NodeType.CODE_BLOCK, text + '\n'],
        ]) {
          const doc = parser.parse(source, dialect);
          const index = first(doc, type);
          assert.ok(doc.joinedText(index) === expected, `dialect=${dialect}, type=${type}, width=${width}, before=${before}`);
          for (const child of doc.children(index)) {
            assert.ok(doc.length(child) <= 65535);
            assert.ok(!doc.text(child).includes('\uFFFD'));
          }
        }
      }
    }
    // Several consecutive splits, rather than only the first chunk boundary.
    const text = '😀'.repeat(50000);
    const doc = parser.parse(text, dialect);
    assert.ok(doc.joinedText(first(doc, NodeType.PARAGRAPH)) === text, `repeated paragraph splits, dialect=${dialect}`);
    assert.ok([...doc.children(1)].length > 2);
    const fenced = parser.parse('```\n' + text + '\n```', Dialect.COMMONMARK);
    assert.ok(fenced.joinedText(first(fenced, NodeType.CODE_BLOCK)) === text + '\n', 'repeated fenced-code splits');
    const html = '<div>' + text + '</div>';
    const raw = parser.parse(html, dialect);
    assert.ok(raw.joinedText(first(raw, NodeType.HTML_BLOCK)) === html, `repeated HTML splits, dialect=${dialect}`);
  }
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
        for (const field of [urlField, titleField]) {
          assert.equal(doc.text(field), '');
          assert.ok([...doc.children(field)].length > 1);
          for (const chunk of doc.children(field)) {
            assert.ok(doc.length(chunk) <= 65535);
            assert.ok(!doc.text(chunk).includes('\uFFFD'));
          }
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
