import test from 'node:test';
import assert from 'node:assert/strict';
import { isMobiusDocument } from '../src/core/document';

test('rejects documents that are not file-backed Mobius .biu documents', () => {
    assert.equal(isMobiusDocument({
        languageId: 'mobius',
        uri: { scheme: 'file', fsPath: '/workspace/demo.biu' }
    }), true);
    assert.equal(isMobiusDocument({
        languageId: 'plaintext',
        uri: { scheme: 'file', fsPath: '/workspace/demo.biu' }
    }), false);
    assert.equal(isMobiusDocument({
        languageId: 'mobius',
        uri: { scheme: 'untitled', fsPath: '/workspace/demo.biu' }
    }), false);
    assert.equal(isMobiusDocument({
        languageId: 'mobius',
        uri: { scheme: 'file', fsPath: '/workspace/demo.txt' }
    }), false);
});
