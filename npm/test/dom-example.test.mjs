import assert from 'node:assert/strict';
import test from 'node:test';
import {createParser} from '../dist/node.js';
import {domCases} from '../../test/browser/dom-cases.js';

// Just the DOM calls the starter demonstrates. No HTML parsing, query engine,
// entity emulation, append(), or innerHTML. The same cases also run in browsers.
const document = {
  createTextNode(text) { return {nodeType: 3, textContent: text}; },
  createElement(tag) {
    return {
      nodeType: 1, localName: tag, childNodes: [], attributes: new Map(),
      appendChild(node) {
        assert.equal(typeof node, 'object');
        this.childNodes.push(node);
        return node;
      },
      setAttribute(name, value) { this.attributes.set(name, value); },
      getAttribute(name) { return this.attributes.get(name) ?? null; },
      set className(value) { this.setAttribute('class', value); },
      set textContent(value) { this.childNodes = value ? [document.createTextNode(value)] : []; },
      get textContent() { return this.childNodes.map(node => node.textContent).join(''); },
    };
  },
};
const original = Object.getOwnPropertyDescriptor(globalThis, 'document');
Object.defineProperty(globalThis, 'document', {value: document, configurable: true});
test.after(() => {
  if (original) Object.defineProperty(globalThis, 'document', original);
  else delete globalThis.document;
});
domCases(test, assert, await createParser());
