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

const resourceFiles = [
    'biu_lldb.py',
    'biu_codelldb_ui.py',
    'biu_codelldb_ui.html',
    'biu_codelldb_ui.js'
];
for (const resourceFile of resourceFiles) {
    const source = path.join(repositoryRoot, 'tools', 'lldb', resourceFile);
    const destination = path.join(extensionRoot, 'resources', 'lldb', resourceFile);
    await mkdir(path.dirname(destination), { recursive: true });
    await copyFile(source, destination);
    console.log(`copied ${path.relative(extensionRoot, destination)}`);
}
