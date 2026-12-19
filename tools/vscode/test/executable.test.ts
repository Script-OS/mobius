import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs';
import * as os from 'node:os';
import * as path from 'node:path';
import { resolveExecutable } from '../src/core/executable';

test('resolves an executable in PATH and rejects missing commands', async (t) => {
    if (process.platform === 'win32') {
        t.skip('The POSIX executable fixture does not model Windows PATHEXT.');
        return;
    }
    const directory = await fs.promises.mkdtemp(path.join(os.tmpdir(), 'mobius-executable-'));
    try {
        const executable = path.join(directory, 'biu');
        await fs.promises.writeFile(executable, '#!/bin/sh\nexit 0\n', { mode: 0o755 });
        assert.equal(await resolveExecutable('biu', {
            envPath: directory,
            platform: process.platform
        }), executable);
        assert.equal(await resolveExecutable('missing-biu', {
            envPath: directory,
            platform: process.platform
        }), undefined);
        assert.equal(await resolveExecutable(executable, {
            platform: process.platform
        }), executable);
        assert.equal(await resolveExecutable('./biu', {
            cwd: directory,
            platform: process.platform
        }), executable);
    } finally {
        await fs.promises.rm(directory, { recursive: true, force: true });
    }
});
