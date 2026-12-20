import test from 'node:test';
import assert from 'node:assert/strict';
import * as path from 'node:path';
import {
    classifyMobiusDebugEntry,
    prepareMobiusDebugConfiguration,
    validateMobiusDebugEntry,
    type DebugEntryStatPath,
    type MobiusDebugEntry
} from '../src/core/debugEntry';

function statMap(entries: Record<string, 'file' | 'directory'>): DebugEntryStatPath {
    const normalized = new Map(Object.entries(entries).map(([entryPath, kind]) =>
        [path.resolve(entryPath), kind]));
    return async (entryPath) => {
        const kind = normalized.get(path.resolve(entryPath));
        if (kind === undefined)
            return undefined;
        return {
            isFile: () => kind === 'file',
            isDirectory: () => kind === 'directory'
        };
    };
}

test('classifies Mobius source files, directories, executables and missing paths', async () => {
    const stats = statMap({
        '/workspace/demo.biu': 'file',
        '/workspace/pkg': 'directory',
        '/workspace/pkg/pkg.biu': 'file',
        '/workspace/empty-pkg': 'directory',
        '/workspace/bin/demo': 'file'
    });

    assert.deepEqual(
        await classifyMobiusDebugEntry(
            { sourceLanguages: ['mobius'], program: '/workspace/demo.biu' },
            stats
        ),
        { kind: 'file', path: '/workspace/demo.biu', exists: true }
    );

    assert.deepEqual(
        await classifyMobiusDebugEntry(
            { sourceLanguages: ['mobius'], program: '/workspace/missing.biu' },
            stats
        ),
        { kind: 'file', path: '/workspace/missing.biu', exists: false }
    );

    assert.deepEqual(
        await classifyMobiusDebugEntry(
            { sourceLanguages: ['mobius'], program: '/workspace/pkg' },
            stats
        ),
        {
            kind: 'directory',
            path: '/workspace/pkg',
            implementationPath: '/workspace/pkg/pkg.biu',
            exists: true,
            implementationExists: true
        }
    );

    const emptyPackage = await classifyMobiusDebugEntry(
        { sourceLanguages: ['mobius'], program: '/workspace/empty-pkg' },
        stats
    );
    assert.equal(emptyPackage?.kind, 'directory');
    if (emptyPackage?.kind !== 'directory')
        throw new Error('expected a directory entry');
    assert.equal(emptyPackage.implementationExists, false);

    assert.equal(await classifyMobiusDebugEntry(
        { sourceLanguages: ['mobius'], program: '/workspace/bin/demo' },
        stats
    ), undefined);
    assert.equal(await classifyMobiusDebugEntry(
        { sourceLanguages: ['mobius'], program: '/workspace/missing' },
        stats
    ), undefined);
    assert.equal(await classifyMobiusDebugEntry(
        { sourceLanguages: ['cpp'], program: '/workspace/demo.biu' },
        stats
    ), undefined);
});

test('resolves relative Mobius entries against the workspace directory', async () => {
    const stats = statMap({ '/workspace/demo.biu': 'file' });
    const entry = await classifyMobiusDebugEntry(
        { sourceLanguages: ['mobius'], program: 'demo.biu' },
        stats,
        '/workspace'
    );
    assert.deepEqual(entry, {
        kind: 'file',
        path: '/workspace/demo.biu',
        exists: true
    });
});

test('reports invalid Mobius debug entries with actionable messages', () => {
    assert.match(
        validateMobiusDebugEntry({
            kind: 'file',
            path: '/workspace/missing.biu',
            exists: false
        }) ?? '',
        /找不到 Mobius 调试入口/
    );
    assert.match(
        validateMobiusDebugEntry({
            kind: 'directory',
            path: '/workspace/empty-pkg',
            implementationPath: '/workspace/empty-pkg/empty-pkg.biu',
            exists: true,
            implementationExists: false
        }) ?? '',
        /缺少 \/workspace\/empty-pkg\/empty-pkg\.biu/
    );
    assert.equal(validateMobiusDebugEntry({
        kind: 'directory',
        path: '/workspace/pkg',
        implementationPath: '/workspace/pkg/pkg.biu',
        exists: true,
        implementationExists: true
    }), undefined);
});

test('builds Mobius template entries and replaces only the built program', async () => {
    const original = {
        name: 'Mobius: Debug File',
        type: 'lldb',
        request: 'launch',
        program: '/workspace/demo.biu',
        cwd: '/workspace',
        sourceLanguages: ['mobius']
    };
    let builtEntry: MobiusDebugEntry | undefined;
    const result = await prepareMobiusDebugConfiguration(original, {
        statPath: statMap({ '/workspace/demo.biu': 'file' }),
        buildEntry: async (entry) => {
            builtEntry = entry;
            return { ok: true, program: '/storage/debug/demo' };
        }
    });

    assert.equal(builtEntry?.kind, 'file');
    if (result.kind !== 'built')
        throw new Error('expected a built configuration');
    assert.equal(result.configuration.program, '/storage/debug/demo');
    assert.equal(result.configuration.cwd, '/workspace');
    assert.equal(result.configuration.name, 'Mobius: Debug File');
    assert.notEqual(result.configuration, original);
    assert.equal(original.program, '/workspace/demo.biu');
});

test('does not rebuild manual Mobius configurations or non-Mobius configurations', async () => {
    let buildCalls = 0;
    const manual = {
        sourceLanguages: ['mobius'],
        program: '/workspace/bin/demo'
    };
    const manualResult = await prepareMobiusDebugConfiguration(manual, {
        statPath: statMap({ '/workspace/bin/demo': 'file' }),
        buildEntry: async () => {
            buildCalls += 1;
            return { ok: true, program: '/storage/debug/demo' };
        }
    });
    assert.equal(manualResult.kind, 'unchanged');
    if (manualResult.kind !== 'unchanged')
        throw new Error('expected the manual configuration to remain unchanged');
    assert.equal(manualResult.configuration, manual);

    const nonMobius = {
        sourceLanguages: ['cpp'],
        program: '/workspace/demo.biu'
    };
    const nonMobiusResult = await prepareMobiusDebugConfiguration(nonMobius, {
        statPath: statMap({ '/workspace/demo.biu': 'file' }),
        buildEntry: async () => {
            buildCalls += 1;
            return { ok: true, program: '/storage/debug/demo' };
        }
    });
    assert.equal(nonMobiusResult.kind, 'unchanged');
    if (nonMobiusResult.kind !== 'unchanged')
        throw new Error('expected the non-Mobius configuration to remain unchanged');
    assert.equal(nonMobiusResult.configuration, nonMobius);
    assert.equal(buildCalls, 0);
});

test('fails Mobius template preparation when entry validation or build fails', async () => {
    let buildCalls = 0;
    const missing = await prepareMobiusDebugConfiguration({
        sourceLanguages: ['mobius'],
        program: '/workspace/missing.biu'
    }, {
        statPath: statMap({}),
        buildEntry: async () => {
            buildCalls += 1;
            return { ok: true, program: '/storage/debug/demo' };
        }
    });
    assert.equal(missing.kind, 'failed');
    if (missing.kind !== 'failed')
        throw new Error('expected invalid entry preparation to fail');
    assert.match(missing.message, /找不到 Mobius 调试入口/);
    assert.equal(buildCalls, 0);

    const buildFailure = await prepareMobiusDebugConfiguration({
        sourceLanguages: ['mobius'],
        program: '/workspace/demo.biu'
    }, {
        statPath: statMap({ '/workspace/demo.biu': 'file' }),
        buildEntry: async () => ({
            ok: false,
            message: '找不到 Mobius 编译器',
            openSettings: true
        })
    });
    assert.equal(buildFailure.kind, 'failed');
    if (buildFailure.kind !== 'failed')
        throw new Error('expected build failure preparation to fail');
    assert.equal(buildFailure.message, '找不到 Mobius 编译器');
    assert.equal(buildFailure.openSettings, true);

    const thrown = await prepareMobiusDebugConfiguration({
        sourceLanguages: ['mobius'],
        program: '/workspace/demo.biu'
    }, {
        statPath: statMap({ '/workspace/demo.biu': 'file' }),
        buildEntry: async () => {
            throw new Error('spawn failed');
        }
    });
    assert.equal(thrown.kind, 'failed');
    if (thrown.kind !== 'failed')
        throw new Error('expected thrown build preparation to fail');
    assert.equal(thrown.message, 'spawn failed');
});
