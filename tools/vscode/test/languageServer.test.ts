import test from 'node:test';
import assert from 'node:assert/strict';
import {
    COMPILER_PATH_SETTING,
    createLanguageServerLaunchSpec
} from '../src/core/languageServer';

test('language server launches biu ls in the workspace root', () => {
    const spec = createLanguageServerLaunchSpec('/opt/mobius/biu', '/workspace');
    assert.deepEqual(spec, {
        command: '/opt/mobius/biu',
        args: ['ls'],
        cwd: '/workspace'
    });
    const noWorkspace = createLanguageServerLaunchSpec('biu');
    assert.equal(noWorkspace.command, 'biu');
    assert.deepEqual(noWorkspace.args, ['ls']);
    assert.equal(noWorkspace.cwd, undefined);
});

test('compiler setting key is stable', () => {
    assert.equal(COMPILER_PATH_SETTING, 'mobius.compilerPath');
});
