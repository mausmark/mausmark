import {Dialect, NodeType, ParseMode} from '../../npm/dist/abi.js';
import {renderToDom} from '../../npm/dom-example.js';

// Shared with the Node smoke tests; browser runs exercise the native DOM.
export function domCases(test, assert, parser) {
  function snapshot(node) {
    if (node.nodeType === 3) return node.textContent;
    const attributes = {};
    for (const name of ['href', 'src', 'title', 'alt', 'start', 'class', 'align']) {
      const value = node.getAttribute(name);
      if (value !== null) attributes[name] = value;
    }
    return [node.localName, attributes, ...Array.from(node.childNodes, snapshot)];
  }
  function render(source, dialect = Dialect.COMMONMARK) {
    const root = document.createElement('main');
    renderToDom(parser.parse(source, dialect), root);
    return root;
  }

  test('DOM starter: table cells, alignment and leaf text', () => {
    const source = '| Left | Mid | Right |\n| :--- | :---: | ---: |\n| **bold** | x |\n| 1 | 2 | 3 | ignored |\n';
    const doc = parser.parse(source, Dialect.MARKDOWN);
    const table = [...doc.children(0)][0];
    const header = [...doc.children(table)][0];
    const cell = [...doc.children(header)][0];
    assert.equal(doc.type(cell), NodeType.TABLE_CELL);
    const [leaf] = doc.children(cell);
    assert.equal(doc.type(leaf), NodeType.TEXT);
    assert.equal(doc.text(leaf), 'Left');
    assert.equal(doc.text(cell), '');
    assert.equal(doc.joinedText(cell), 'Left');
    assert.deepEqual(snapshot(render(source, Dialect.MARKDOWN)), ['main', {},
      ['table', {},
        ['thead', {}, ['tr', {}, ['th', {align: 'left'}, 'Left'],
          ['th', {align: 'center'}, 'Mid'], ['th', {align: 'right'}, 'Right']]],
        ['tbody', {},
          ['tr', {}, ['td', {align: 'left'}, ['strong', {}, 'bold']],
            ['td', {align: 'center'}, 'x'], ['td', {align: 'right'}]],
          ['tr', {}, ['td', {align: 'left'}, '1'], ['td', {align: 'center'}, '2'],
            ['td', {align: 'right'}, '3']]]]]);
  });

  for (const dialect of [Dialect.MARKDOWN, Dialect.COMMONMARK]) {
    test(`DOM starter: wikilinks and math (dialect ${dialect})`, () => {
      const source = '[[A B|*alias*]] ![[file|]] $x$ $$y$$\n\n$$\na < b\n$$';
      const mode = dialect | ParseMode.WIKILINK | ParseMode.MATH;
      assert.deepEqual(snapshot(render(source, mode)), ['main', {},
        ['p', {}, ['a', {href: 'A%20B', class: 'wikilink'}, ['em', {}, 'alias']], ' ',
          ['a', {href: 'file', class: 'wikilink embed'}, 'file'], ' ',
          ['span', {class: 'math inline'}, 'x'], ' ', ['span', {class: 'math display'}, 'y']],
        ['div', {class: 'math display'}, 'a < b']]);
    });

    test(`DOM starter: Unicode and mixed formatting (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('# Grüße 世界 ©\n\nHello **world** and *friends* 😀.', dialect)),
        ['main', {}, ['h1', {}, 'Grüße 世界 ©'],
          ['p', {}, 'Hello ', ['strong', {}, 'world'], ' and ', ['em', {}, 'friends'], ' 😀.']]);
    });

    test(`DOM starter: entities are literal text (dialect ${dialect})`, () => {
      assert.equal(render('© &copy; &#169; &notit;', dialect).textContent, '© &copy; &#169; &notit;');
    });

    test(`DOM starter: text joins and hard breaks (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('one\ntwo  \nthree', dialect)),
        ['main', {}, ['p', {}, 'one', '\ntwo ', ['br', {}], '\nthree']]);
    });

    test(`DOM starter: code uses literal text (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('`<b> &copy; ©`\n\n    <tag> &copy;\n', dialect)),
        ['main', {}, ['p', {}, ['code', {}, '<b> &copy; ©']],
          ['pre', {}, ['code', {}, '<tag> &copy;\n']]]);
    });

    test(`DOM starter: simple link and image fields (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('[**Go**](/path "世界 ©") ![猫 ©](/cat.png "Cat")', dialect)),
        ['main', {}, ['p', {}, ['a', {href: '/path', title: '世界 ©'}, ['strong', {}, 'Go']],
          ' ', ['img', {src: '/cat.png', title: 'Cat', alt: '猫 ©'}]]]);
    });

    test(`DOM starter: link fields are not decoded or unescaped (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('[x](/a&amp;b "\\! &copy;")', dialect)),
        ['main', {}, ['p', {}, ['a', {href: '/a&amp;b', title: '\\! &copy;'}, 'x']]]);
    });

    test(`DOM starter: empty and absent titles are omitted (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('[x](/a) [y](/b "")', dialect)),
        ['main', {}, ['p', {}, ['a', {href: '/a'}, 'x'], ' ', ['a', {href: '/b'}, 'y']]]);
    });

    test(`DOM starter: missing reference forms keep their brackets (dialect ${dialect})`, () => {
      const root = render('[**x**][id] ![cat][id] [id][] [id]', dialect);
      assert.deepEqual(snapshot(root), ['main', {}, ['p', {},
        '[', ['strong', {}, 'x'], '][id]', ' ', '![cat', '][id]', ' ', '[', 'id', '][]', ' ', '[', 'id', ']']]);
    });

    test(`DOM starter: missing references keep blanks between brackets (dialect ${dialect})`, () => {
      assert.equal(render('[a] [b] ![c]  [d] [e] []', dialect).textContent, '[a] [b] ![c]  [d] [e] []');
    });

    test(`DOM starter: reference links and images use lowercase labels (dialect ${dialect})`, () => {
      const root = render('[**x**][ID] ![cat][Id] [id][] [ID]\n\n[id]: /target "Title"', dialect);
      assert.deepEqual(snapshot(root), ['main', {}, ['p', {},
        ['a', {href: '/target', title: 'Title'}, ['strong', {}, 'x']], ' ',
        ['img', {src: '/target', title: 'Title', alt: 'cat'}], ' ',
        ['a', {href: '/target', title: 'Title'}, 'id'], ' ',
        ['a', {href: '/target', title: 'Title'}, 'ID']]]);
    });

    test(`DOM starter: first reference definition wins, including in containers (dialect ${dialect})`, () => {
      const root = render('> [ID]: /first\n\n[id]: /second\n\n[x][id]', dialect);
      assert.deepEqual(snapshot(root), ['main', {}, ['blockquote', {}],
        ['p', {}, ['a', {href: '/first'}, 'x']]]);
    });

    test(`DOM starter: reference table has no inherited keys (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('[x][constructor] [y][__proto__]\n\n[__proto__]: /safe', dialect)),
        ['main', {}, ['p', {}, '[', 'x', '][constructor]', ' ', ['a', {href: '/safe'}, 'y']]]);
    });

    test(`DOM starter: autolinks (dialect ${dialect})`, () => {
      assert.deepEqual(snapshot(render('<https://example.com> <a@example.com>', dialect)),
        ['main', {}, ['p', {}, ['a', {href: 'https://example.com'}, 'https://example.com'],
          ' ', ['a', {href: 'mailto:a@example.com'}, 'a@example.com']]]);
    });

    test(`DOM starter: HTML remains text (dialect ${dialect})`, () => {
      assert.equal(render('<div>© &copy;</div>', dialect).textContent, '<div>© &copy;</div>');
      assert.equal(render('before <b>©</b> after', dialect).textContent, 'before <b>©</b> after');
    });
  }

  test('DOM starter: Unicode and literal entities survive chunk boundaries', () => {
    for (const tail of ['&copy;', '😀\uFEFF']) {
      const source = 'a'.repeat(65534) + tail;
      assert.equal(render(source).textContent === source, true);
    }
  });

  test('DOM starter: fenced code info chooses a language class', () => {
    assert.deepEqual(snapshot(render('```js extra\nconst x = "© &copy;";\n```')),
      ['main', {}, ['pre', {}, ['code', {class: 'language-js'}, 'const x = "© &copy;";\n']]]);
  });

  test('DOM starter: tight lists, ordered starts and nesting', () => {
    assert.deepEqual(snapshot(render('3. one\n4. **two**')),
      ['main', {}, ['ol', {start: '3'}, ['li', {}, 'one'], ['li', {}, ['strong', {}, 'two']]]]);
    assert.deepEqual(snapshot(render('- outer\n  - inner')),
      ['main', {}, ['ul', {}, ['li', {}, 'outer', ['ul', {}, ['li', {}, 'inner']]]]]);
  });

  test('DOM starter: loose lists retain paragraph wrappers', () => {
    assert.deepEqual(snapshot(render('- one\n\n- two')),
      ['main', {}, ['ul', {}, ['li', {}, ['p', {}, 'one']], ['li', {}, ['p', {}, 'two']]]]);
  });

  test('DOM starter: quotes and thematic breaks', () => {
    assert.deepEqual(snapshot(render('> hello\n\n---')),
      ['main', {}, ['blockquote', {}, ['p', {}, 'hello']], ['hr', {}]]);
  });

  test('DOM starter: brace and custom-block customization points', () => {
    assert.deepEqual(snapshot(render('hello {my **dudes** and {`x`}} buy {}', Dialect.MARKDOWN)),
      ['main', {}, ['p', {}, 'hello ', '{', 'my ', ['strong', {}, 'dudes'],
        ' and ', '{', ['code', {}, 'x'], '}', '}', ' buy ', '{', '}']]);
    assert.equal(render('{\nraw **©** &copy;\n}', Dialect.MARKDOWN).textContent, 'raw **©** &copy;\n');
  });

  test('DOM starter: existing parent content is preserved', () => {
    const root = document.createElement('main');
    root.textContent = 'existing';
    renderToDom(parser.parse('**new**'), root);
    assert.deepEqual(snapshot(root), ['main', {}, 'existing', ['p', {}, ['strong', {}, 'new']]]);
  });
}
