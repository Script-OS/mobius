import test from 'node:test';
import assert from 'node:assert/strict';
import * as path from 'node:path';
import {
    buildArgs,
    compilerFailureDetail,
    formatShellCommand,
    isCompilerFailure,
    isMobiusFilePath,
    quoteShellArg,
    resolveCompilerPath,
    runArgs,
    workingDirectoryFor
} from '../src/core/compiler';

test('resolveCompilerPath defaults, resolves absolute and workspace-relative paths', () => {
    assert.equal(resolveCompilerPath(undefined, '/workspace'), 'biu');
    assert.equal(resolveCompilerPath('  ', '/workspace'), 'biu');
    assert.equal(resolveCompilerPath('biu', '/workspace'), 'biu');
    assert.equal(resolveCompilerPath('/opt/mobius/biu', '/workspace'), '/opt/mobius/biu');
    assert.equal(resolveCompilerPath('tools/biu', '/workspace'),
        path.resolve('/workspace', 'tools/biu'));
});

test('working directory and file checks', () => {
    assert.equal(workingDirectoryFor('/workspace/src/demo.biu', '/workspace'), '/workspace');
    assert.equal(workingDirectoryFor('/workspace/src/demo.biu'), path.dirname('/workspace/src/demo.biu'));
    assert.equal(isMobiusFilePath('/workspace/demo.biu'), true);
    assert.equal(isMobiusFilePath('/workspace/demo.BIU'), true);
    assert.equal(isMobiusFilePath('/workspace/demo.txt'), false);
});

test('build and run arguments', () => {
    assert.deepEqual(buildArgs('/workspace/demo.biu'), ['build', '/workspace/demo.biu']);
    assert.deepEqual(runArgs('/workspace/demo.biu'), ['run', '/workspace/demo.biu']);
});

test('detects compiler failures from exit codes and spawn errors', () => {
    assert.equal(isCompilerFailure({ exitCode: 0 }), false);
    assert.equal(isCompilerFailure({ exitCode: 1 }), true);
    assert.equal(isCompilerFailure({ exitCode: null }), true);
    assert.equal(isCompilerFailure({ exitCode: 0, error: new Error('spawn failed') }), true);
    assert.equal(isCompilerFailure({ exitCode: null, error: new Error('spawn failed') }), true);
});

test('describes compiler failures from exit codes and spawn errors', () => {
    assert.equal(compilerFailureDetail({ exitCode: 1 }), '退出码 1');
    assert.equal(compilerFailureDetail({ exitCode: null }), '退出码 未知');
    assert.equal(compilerFailureDetail({ exitCode: null, error: new Error('spawn failed') }),
        'spawn failed');
    assert.equal(compilerFailureDetail({ exitCode: null, error: 'string error' }),
        'string error');
});

test('POSIX shell quoting', () => {
    assert.equal(quoteShellArg('biu', 'linux'), 'biu');
    assert.equal(quoteShellArg('/tmp/with space/biu', 'linux'), "'/tmp/with space/biu'");
    assert.equal(quoteShellArg("a'b", 'linux'), "'a'\\''b'");
    assert.equal(quoteShellArg('', 'linux'), "''");
    assert.equal(
        formatShellCommand('/opt/my biu', ['run', '/tmp/a b.biu'], 'linux'),
        "'/opt/my biu' run '/tmp/a b.biu'"
    );
});

test('Windows shell quoting', () => {
    assert.equal(quoteShellArg('C:\\Mobius\\biu.exe', 'win32'), '"C:\\Mobius\\biu.exe"');
    assert.equal(quoteShellArg('C:\\Program Files\\Mobius\\biu.exe', 'win32'),
        '"C:\\Program Files\\Mobius\\biu.exe"');
    assert.equal(quoteShellArg('a"b', 'win32'), '"a\\"b"');
    assert.equal(quoteShellArg('', 'win32'), '""');
});
