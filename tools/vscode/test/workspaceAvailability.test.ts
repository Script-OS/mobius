import test from 'node:test';
import assert from 'node:assert/strict';
import {
    MobiusWorkspaceAvailability,
    type MobiusWorkspaceProbe
} from '../src/core/workspaceAvailability';

function createProbe(folders: Record<string, { biu: boolean; packageYaml: boolean }>): {
    probe: MobiusWorkspaceProbe;
    biuCalls: string[];
    packageCalls: string[];
} {
    const biuCalls: string[] = [];
    const packageCalls: string[] = [];
    return {
        biuCalls,
        packageCalls,
        probe: {
            async hasBiuFiles(folderKey) {
                biuCalls.push(folderKey);
                return folders[folderKey]?.biu ?? false;
            },
            async hasPackageYaml(folderKey) {
                packageCalls.push(folderKey);
                return folders[folderKey]?.packageYaml ?? false;
            }
        }
    };
}

test('detects and caches Mobius workspaces by folder', async () => {
    const { probe, biuCalls, packageCalls } = createProbe({
        'folder-a': { biu: true, packageYaml: false },
        'folder-b': { biu: false, packageYaml: true },
        'folder-c': { biu: false, packageYaml: false }
    });
    const availability = new MobiusWorkspaceAvailability(probe);

    assert.equal(await availability.isMobiusWorkspace('folder-a'), true);
    assert.equal(await availability.isMobiusWorkspace('folder-a'), true);
    assert.equal(await availability.isMobiusWorkspace('folder-b'), true);
    assert.equal(await availability.isMobiusWorkspace('folder-c'), false);
    assert.equal(await availability.isMobiusWorkspace('folder-c'), false);

    assert.equal(biuCalls.filter((key) => key === 'folder-a').length, 1);
    assert.equal(packageCalls.filter((key) => key === 'folder-b').length, 1);
    assert.equal(packageCalls.filter((key) => key === 'folder-a').length, 0);
    assert.equal(biuCalls.filter((key) => key === 'folder-c').length, 1);
    assert.equal(packageCalls.filter((key) => key === 'folder-c').length, 1);
});

test('keeps folder switching independent and clears cached results', async () => {
    const { probe, biuCalls } = createProbe({
        'folder-a': { biu: true, packageYaml: false },
        'folder-b': { biu: false, packageYaml: false }
    });
    const availability = new MobiusWorkspaceAvailability(probe);

    assert.equal(await availability.isMobiusWorkspace('folder-a'), true);
    assert.equal(await availability.isMobiusWorkspace('folder-b'), false);
    assert.equal(await availability.isMobiusWorkspace('folder-a'), true);
    assert.equal(biuCalls.filter((key) => key === 'folder-a').length, 1);

    availability.clear();
    assert.equal(await availability.isMobiusWorkspace('folder-a'), true);
    assert.equal(biuCalls.filter((key) => key === 'folder-a').length, 2);
});
