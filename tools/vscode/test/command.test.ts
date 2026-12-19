import test from 'node:test';
import assert from 'node:assert/strict';
import { saveDocumentForCommand } from '../src/core/command';

test('command save succeeds for a saved document', async () => {
    const calls: number[] = [];
    await saveDocumentForCommand({
        save: async () => {
            calls.push(1);
            return true;
        }
    });
    assert.equal(calls.length, 1);
});

test('command save reports a failed save', async () => {
    await assert.rejects(
        saveDocumentForCommand({ save: async () => false }),
        /无法保存当前 Mobius 文档/
    );
});
