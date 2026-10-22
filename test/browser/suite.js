import {createParser, Dialect} from 'mausmark';
import {renderToDom} from '../../dom-example.js';
import {sourceCases} from './source-cases.js';

export async function run() {
  const parser = await createParser();
  const results = [];
  const assert = {
    equal(actual, expected) {
      if (actual !== expected) throw new Error(`expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
    },
    ok(value, message = 'expected a truthy value') {
      if (!value) throw new Error(message);
    },
  };
  function test(name, body) {
    try {
      body();
      results.push({name, passed: true});
    } catch (error) {
      results.push({name, passed: false, error: String(error)});
    }
  }
  function rendered(source, check) {
    const root = document.createElement('main');
    renderToDom(parser.parse(source, Dialect.COMMONMARK), root, {referenceMatching: 'commonmark'});
    check(root);
  }

  sourceCases(test, assert, parser);

  for (const [raw, expected] of [
    ['&#92;!', '\\!'],
    ['\\&copy;', '&copy;'],
    ['&copy;', '©'],
    ['\\!', '!'],
  ]) {
    for (const reference of [false, true]) {
      test(`DOM ${reference ? 'reference' : 'inline'} fields decode ${JSON.stringify(raw)} once`, () => {
        const target = `/path/${raw}`;
        const source = reference
          ? `[x][id]\n\n[id]: ${target} "${raw}"`
          : `[x](${target} "${raw}")`;
        rendered(source, root => {
          const link = root.querySelector('a');
          assert.ok(link);
          assert.equal(link.getAttribute('title'), expected);
          assert.equal(link.getAttribute('href'), `/path/${expected}`);
        });
      });
    }
  }

  for (const raw of ['&copy', '&notit;', '&#65', '&#x41']) {
    test(`DOM leaves invalid CommonMark reference ${JSON.stringify(raw)} literal`, () => {
      rendered(`${raw} [x](/${raw} "${raw}") ![${raw}](/image)`, root => {
        assert.equal(root.querySelector('p').firstChild.textContent, `${raw} `);
        assert.equal(root.querySelector('a').getAttribute('href'), `/${raw}`);
        assert.equal(root.querySelector('a').getAttribute('title'), raw);
        assert.equal(root.querySelector('img').getAttribute('alt'), raw);
      });
    });
  }

  test('DOM decodes valid CommonMark named and numeric references', () => {
    rendered('&copy; &#65; &#x41;', root => assert.equal(root.textContent, '© A A'));
  });

  for (const [raw, expected] of [
    ['&#0; &#xD800; &#1114112;', '\ufffd \ufffd \ufffd'],
    ['&#128; &#x80;', '\u0080 \u0080'],
    ['&#12345678; &#x1234567; &unknown;', '&#12345678; &#x1234567; &unknown;'],
    ['&NotEqualTilde;', '\u2242\u0338'],
    ['&semi; &notin; &notit;', '; ∉ &notit;'],
  ]) {
    test(`DOM numeric and named entity rules: ${raw}`, () => {
      rendered(raw, root => assert.equal(root.textContent, expected));
    });
  }

  test('DOM independently decodes destination and title escapes', () => {
    rendered('[x](/&#92;! "\\&copy;")', root => {
      assert.equal(root.querySelector('a').getAttribute('href'), '/\\!');
      assert.equal(root.querySelector('a').getAttribute('title'), '&copy;');
    });
  });

  test('DOM decodes numeric references across chunk seams', () => {
    for (let split = 1; split < '&#x1F600;'.length; split++) {
      const prefix = 'a'.repeat(65535 - split);
      rendered(prefix + '&#x1F600;', root => {
        assert.ok(root.textContent === prefix + '😀', `numeric reference split at ${split}`);
      });
    }
  });

  for (const prefixLength of [65529, 65530, 65531, 65532, 65533, 65534, 65535]) {
    test(`DOM decodes an entity across the text slice cap after ${prefixLength} bytes`, () => {
      const prefix = 'a'.repeat(prefixLength);
      rendered(prefix + '&copy;', root => {
        assert.ok(root.textContent === prefix + '©', 'entity decoding must not depend on the chunk boundary');
      });
    });
  }

  test('DOM does not decode across literal, markup or soft-break boundaries', () => {
    rendered('\\&copy; &*copy;* &\ncopy;', root => {
      assert.equal(root.textContent, '&copy; &copy; &\ncopy;');
    });
  });
  return results;
}
