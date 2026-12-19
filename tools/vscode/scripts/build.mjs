import * as esbuild from 'esbuild';
import { copyFile, mkdir } from 'node:fs/promises';
import * as path from 'node:path';
import { fileURLToPath } from 'node:url';

const extensionRoot = path.resolve(fileURLToPath(new URL('..', import.meta.url)));
const repositoryRoot = path.resolve(extensionRoot, '..', '..');

await esbuild.build({
    entryPoints: [path.join(extensionRoot, 'src', 'extension.ts')],
    bundle: true,
    format: 'cjs',
    platform: 'node',
    target: 'node20',
    outfile: path.join(extensionRoot, 'dist', 'extension.js'),
    external: ['vscode'],
    sourcemap: true,
    logLevel: 'info'
});

const pluginSource = path.join(repositoryRoot, 'tools', 'lldb', 'biu_lldb.py');
const pluginDestination = path.join(extensionRoot, 'resources', 'lldb', 'biu_lldb.py');
await mkdir(path.dirname(pluginDestination), { recursive: true });
await copyFile(pluginSource, pluginDestination);
console.log(`copied ${path.relative(extensionRoot, pluginDestination)}`);
