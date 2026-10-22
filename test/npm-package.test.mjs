import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';
import { execFileSync } from 'node:child_process';
import { runInNewContext } from 'node:vm';
import {
  ABI_VERSION, Dialect, Join, ListFlags, NODE_SIZE, NODE_TYPE_MAX, NodeLayout, NodeType, ReferenceStyle, createParser,
} from '../dist/node.js';
import * as demoABI from '../web/abi.js';
import { referenceTable } from '../web/refs.js';
import { renderToDom } from '../dom-example.js';

const parser = await createParser();

test('packed package includes the Unicode and HTML data notices', async () => {
  const report = JSON.parse(execFileSync('npm', ['pack', '--dry-run', '--ignore-scripts', '--json'], {
    cwd: new URL('../', import.meta.url), encoding: 'utf8',
  }));
  // npm <=11 reports an array; npm 12 reports an object keyed by package name.
  const [artifact] = Array.isArray(report) ? report : Object.values(report);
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

test('public constants expose the C wire values', () => {
  assert.equal(NodeType.DOC, 0);
  assert.equal(NodeType.HTML_BLOCK, 7);
  assert.equal(NodeType.LITERAL_TEXT, 20);
  assert.equal(NodeType.LABEL, 24);
  assert.equal(NodeType.HEADING, 2);
  assert.equal(NODE_SIZE, 16);
  assert.deepEqual(NodeLayout, { TYPE: 0, LEVEL: 1, FLAGS: 2, SUBTREE_END: 4, OFFSET: 8, LENGTH: 12 });
  assert.equal(NodeType.BRACE_SPAN, 25);
  assert.equal(NODE_TYPE_MAX, NodeType.BRACE_SPAN);
  assert.equal(ABI_VERSION, 5);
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

test('the DOM example renders brace delimiters around rich children without a wrapper element', () => {
  function element(tag) {
    return {tag, parts: [], append(...parts) { this.parts.push(...parts); }};
  }
  function snapshot(node) {
    return typeof node === 'string' ? node : [node.tag, ...node.parts.map(snapshot)];
  }
  const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
  Object.defineProperty(globalThis, 'document', {value: {createElement: element}, configurable: true});
  try {
    const parent = element('root');
    renderToDom(parser.parse('hello {my **dudes** and {`x`}} buy {}'), parent);
    assert.deepEqual(snapshot(parent), ['root', ['p', 'hello ', '{', 'my ', ['strong', 'dudes'],
      ' and ', '{', ['code', 'x'], '}', '}', ' buy ', '{', '}']]);
  } finally {
    if (original) Object.defineProperty(globalThis, 'document', original);
    else delete globalThis.document;
  }
});

test('DOM link and image titles distinguish empty from absent, including first-definition wins', () => {
  function element(tag) {
    const node = {tag, attrs: {}, parts: [],
      setAttribute(name, value) { this.attrs[name] = value; },
      append(...parts) { this.parts.push(...parts); }};
    // Minimal browser entity decoding for the alt-text fixtures.
    if (tag === 'textarea') Object.defineProperty(node, 'innerHTML', {
      set(value) { this.value = value.replace(/&amp;/g, '&').replace(/&ouml;/g, 'ö'); },
    });
    return node;
  }
  function targets(node) {
    if (typeof node === 'string') return [];
    return [...(['a', 'img'].includes(node.tag) ? [node] : []), ...node.parts.flatMap(targets)];
  }
  const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
  Object.defineProperty(globalThis, 'document', {value: {createElement: element}, configurable: true});
  try {
    const cases = [
      ['[x](/u)', [false]],
      ['[x](/u "")', [true]],
      ['[x](/u "t")', [true], 't'],
      ['> `a\n> b` [x](/u "")\n', [true]],
      ['> [x](/u "a\n> b")\n', [true], 'a\nb'],
      ['![*x* &amp;](/u "")', [true]],
      ['![&ouml; \\&amp; `&ouml;`](/u)', [false]],
      ['[x][id]\n\n[id]: /u ""', [true]],
      ['![x][id]\n\n[id]: /u ""', [true]],
      ['[id][] [id]\n\n[id]: /u ""', [true, true]],
      ['[x][id]\n\n[id]: /u ""\n[id]: /later "ignored"', [true]],
      ['[x][id]\n\n[id]: /u\n[id]: /later ""', [false]],
      ['[![x](/i "")](/u)', [false, true]],
    ];
    for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
      for (const [source, presence, title = ''] of cases) {
        const parent = element('root');
        renderToDom(parser.parse(source, dialect), parent);
        const rendered = targets(parent);
        assert.deepEqual(rendered.map(node => Object.hasOwn(node.attrs, 'title')), presence, source);
        for (const node of rendered) {
          if (Object.hasOwn(node.attrs, 'title')) assert.equal(node.attrs.title, title);
        }
        if (source.startsWith('![&ouml;')) {
          // TEXT chunks decode entities; an escaped `&` and code stay literal (CommonMark).
          assert.equal(rendered[0].attrs.alt, dialect === Dialect.COMMONMARK ? 'ö &amp; &ouml;' : 'ö \\& `ö`');
        }
        if (source.startsWith('![*x*')) {
          assert.equal(rendered[0].attrs.alt, dialect === Dialect.COMMONMARK ? 'x &' : '*x* &');
        }
        if (source.includes('/later')) assert.equal(rendered[0].attrs.href, '/u');
      }
    }
  } finally {
    if (original) Object.defineProperty(globalThis, 'document', original);
    else delete globalThis.document;
  }
});

test('DOM reference matching is explicit and independent of the parser dialect', () => {
  const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
  function element(tag) {
    const node = {tag, attrs:{}, parts:[], setAttribute(name,value){this.attrs[name]=value;},
      append(...parts){this.parts.push(...parts);}};
    // The missing-label fixture contains a raw ampersand, not a valid entity.
    if (tag==='textarea') Object.defineProperty(node,'innerHTML',{set(value){this.value=value;}});
    return node;
  }
  function links(node) {
    return typeof node==='string' ? [] : [...(node.tag==='a' ? [node] : []), ...node.parts.flatMap(links)];
  }
  Object.defineProperty(globalThis, 'document', {value:{createElement:element}, configurable:true});
  try {
    const cases = [
      ['[A  B]: /first ""\n[a b]: /second\n\n[a b]', '/second', '/first'],
      ['[SS]: /u\n\n[ẞ]', null, '/u'],
      ['[Σ]: /u\n\n[ς]', null, '/u'],
      ['[a\u00a0b]: /u\n\n[a b]', null, null],
      ['[a&amp;b]: /u\n\n[x][a&b]', null, null],
      ['[a\\!b]: /u\n\n[x][a!b]', null, null],
    ];
    for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
      for (const [source, md, cm] of cases) {
        const doc = parser.parse(source,dialect);
        for (const [referenceMatching, expected] of [['markdown',md],['commonmark',cm]]) {
          // Re-use the same parsed document: selecting lookup does not reparse.
          const parent = element('root');
          renderToDom(doc,parent,{referenceMatching});
          const rendered = links(parent);
          assert.deepEqual(rendered.map(link=>link.attrs.href), expected ? [expected] : []);
          if (expected==='/first') assert.equal(rendered[0].attrs.title,'');
        }
      }
    }
    const parent = element('root');
    renderToDom(parser.parse('[a  b]: /u\n\n[a b]'),parent);
    assert.equal(links(parent).length,0); // default is Markdown, not implicit CM
  } finally {
    if (original) Object.defineProperty(globalThis, 'document', original);
    else delete globalThis.document;
  }
});

test('unresolved references keep link formatting and image alt text across chunks', () => {
  function element(tag) {
    const node = {tag, parts: [], append(...parts) { this.parts.push(...parts); }};
    // Minimal browser entity decoding for this regression's encoded backslash.
    if (tag === 'textarea') Object.defineProperty(node, 'innerHTML', {
      set(value) { this.value = value.replace(/&#92;/g, '\\').replace(/&amp;/g, '&'); },
    });
    return node;
  }
  function text(node) {
    return typeof node === 'string' ? node : node.parts.map(text).join('');
  }
  function tags(node) {
    return typeof node === 'string' ? [] : [node.tag, ...node.parts.flatMap(tags)];
  }
  const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
  Object.defineProperty(globalThis, 'document', {value: {createElement: element}, configurable: true});
  try {
    const label = 'a'.repeat(65534) + '😀tail';
    const tail = ' ' + 'a'.repeat(65534) + '😀tail';
    const alt = '*x* &amp; <b>' + tail;
    // A CommonMark image description is its alt text: markup dropped.
    const cases = [
      ['[*x*][missing\\!]', '[x][missing!]', ['em']],
      ['[*x*][missing\\?]', '[x][missing?]', ['em']],
      ['[x][missing&#92;!]', '[x][missing\\!]', []],
      ['![*x* &amp; <b>][missing\\!]', '![*x* & <b>][missing!]', [], '![x & <b>][missing!]'],
      ['![*x*][]', '![*x*][]', [], '![x][]'],
      ['![*x*]', '![*x*]', [], '![x]'],
      ['> [x][mis\n> sing]\n', '[x][mis\nsing]', []],
      ['> ![a\n> *b* &amp;][missing]\n', '![a\n*b* &][missing]', [], '![a\nb &][missing]'],
      [`[x][${label}]`, `[x][${label}]`, []],
      [`![${alt}][missing]`, `![*x* & <b>${tail}][missing]`, [], `![x & <b>${tail}][missing]`],
    ];
    for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
      for (const [source, expected, formatting, expectedCm = expected] of cases) {
        const doc = parser.parse(source, dialect), parent = element('root');
        renderToDom(doc, parent);
        assert.equal(text(parent), dialect === Dialect.COMMONMARK ? expectedCm : expected);
        const rendered = tags(parent);
        assert.ok(!rendered.includes('a') && !rendered.includes('img'));
        for (const tag of formatting) assert.ok(rendered.includes(tag));
        if (source === `[x][${label}]`) {
          assert.equal(doc.link(first(doc, NodeType.LINK)).label, label);
          assert.ok([...doc.children(first(doc, NodeType.LABEL))].length > 1);
        }
        if (source === `![${alt}][missing]`) {
          assert.equal(doc.joinedText(first(doc, NodeType.IMAGE)),
            dialect === Dialect.COMMONMARK ? 'x &amp; <b>' + tail : alt);
          assert.ok([...doc.children(first(doc, NodeType.IMAGE))].length > 1);
        }
      }
    }
  } finally {
    if (original) Object.defineProperty(globalThis, 'document', original);
    else delete globalThis.document;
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
  assert.equal(raw.joinedText(first(raw, NodeType.CUSTOM)), 'raw **x**\n');
  assert.throws(() => first(raw, NodeType.STRONG), /missing node type/);
  // Resource bounds: deep or unfinished input must remain safe in WASM.
  for (const source of ['{'.repeat(1000) + '**x**' + '}'.repeat(1000), '{'.repeat(10000)]) {
    assert.ok(parser.parse(source).nodeCount > 0);
  }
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

test('image alt joinedText keeps normalized code-span joins', () => {
  const doc = parser.parse('![`a\nb`](/u)', Dialect.COMMONMARK);
  assert.equal(doc.joinedText(first(doc, NodeType.IMAGE)), 'a b');
});

test('DOM image alt resolves nested references and decodes whole text runs', async () => {
  const page = await readFile(new URL('../web/index.html', import.meta.url), 'utf8');
  const webAlt = page.slice(page.indexOf('function altText(d, i) {'), page.indexOf('// Void elements:'));
  function element(tag) {
    const node = {tag, attrs: {}, parts: [],
      setAttribute(name, value) { this.attrs[name] = value; },
      append(...parts) { this.parts.push(...parts); }};
    if (tag === 'textarea') Object.defineProperty(node, 'innerHTML', {
      set(value) { this.value = value.replace(/&copy;/g, '©').replace(/&amp;/g, '&'); },
    });
    return node;
  }
  const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
  Object.defineProperty(globalThis, 'document', {value: {createElement: element}, configurable: true});
  try {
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
      const doc = parser.parse(source, Dialect.COMMONMARK), root = element('root');
      renderToDom(doc, root);
      assert.equal(root.parts[0].parts[0].attrs.alt, want, source.slice(0, 80));
      const d = {
        fieldsEnd(i) { return [...doc.children(i)][0] ?? doc.subtreeEnd(i); },
        skip: i => doc.subtreeEnd(i), type: i => doc.type(i), level: i => doc.level(i),
        off: i => doc.offset(i), len: i => doc.length(i), txt: i => doc.text(i), link: i => doc.link(i),
      };
      const definitionsPresent = source.includes('[id]:');
      const alt = runInNewContext(webAlt + '\naltText(d, image)', {
        d, image: first(doc, NodeType.IMAGE), T: NodeType, REF: ReferenceStyle, Join,
        JOIN: ['', ' ', '\n'],
        semanticText(s) { const area = element('textarea'); area.innerHTML = s; return area.value; },
        referenceLabelText: s => s,
        resolveLink: () => definitionsPresent ? {} : null,
      });
      assert.equal(alt, want, 'web: ' + source.slice(0, 80));
    }
  } finally {
    if (original) Object.defineProperty(globalThis, 'document', original);
    else delete globalThis.document;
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
    assert.deepEqual([...doc.children(title)].map(i => doc.text(i)), ['α\n', 'β']);
    for (const chunk of doc.children(title)) {
      assert.equal(doc.level(chunk), Join.NONE);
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
