import assert from 'node:assert/strict';
import test from 'node:test';
import {createParser} from '../dist/node.js';
import {sourceCases} from '../../test/browser/source-cases.js';

sourceCases(test, assert, await createParser());
