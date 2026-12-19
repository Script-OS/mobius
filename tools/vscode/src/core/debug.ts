import * as crypto from 'node:crypto';
import * as fs from 'node:fs';
import * as path from 'node:path';

export const CODELLDB_EXTENSION_ID = 'vadimcn.vscode-lldb';
export const LLDB_PLUGIN_SETTING = 'mobius.lldb.pluginPath';
export const MOBIUS_LANGUAGE_ID = 'mobius';

export interface DebugConfigurationLike {
    [key: string]: unknown;
    sourceLanguages?: unknown;
    initCommands?: unknown;
    postRunCommands?: unknown;
    expressions?: unknown;
}

export function isMobiusDebugConfiguration(configuration: DebugConfigurationLike): boolean {
    return Array.isArray(configuration.sourceLanguages) &&
        configuration.sourceLanguages.some((language) =>
            typeof language === 'string' && language === MOBIUS_LANGUAGE_ID);
}

export function isCodeLldbAvailable(getExtension: (id: string) => unknown): boolean {
    return getExtension(CODELLDB_EXTENSION_ID) !== undefined;
}

export function quoteLldbArgument(value: string): string {
    return `"${value.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
}

export function pluginImportCommand(pluginPath: string): string {
    return `command script import ${quoteLldbArgument(pluginPath)}`;
}

export function injectMobiusPlugin<T extends DebugConfigurationLike>(configuration: T,
    pluginPath: string): T {
    if (!isMobiusDebugConfiguration(configuration))
        return configuration;
    const existing = configuration.initCommands;
    if (existing !== undefined &&
        (!Array.isArray(existing) || existing.some((command) => typeof command !== 'string')))
        throw new Error('Mobius 调试配置的 initCommands 必须是字符串数组。');
    const initCommands = existing === undefined ? [] : [...(existing as string[])];
    if (!initCommands.some(isMobiusPluginImport))
        initCommands.push(pluginImportCommand(pluginPath));
    const result: DebugConfigurationLike = { ...configuration, initCommands };
    if (result.expressions === undefined)
        result.expressions = 'python';
    return result as T;
}

function isMobiusPluginImport(command: string): boolean {
    return /command\s+script\s+import\b/.test(command) && command.includes('biu_lldb');
}

export function resolvePluginPath(configuredPath: string | undefined,
    bundledPluginPath: string, baseDirectory?: string): string {
    const configured = (configuredPath ?? '').trim();
    if (configured.length === 0)
        return bundledPluginPath;
    if (path.isAbsolute(configured))
        return configured;
    return path.resolve(baseDirectory ?? '.', configured);
}

export async function pluginFileIsReadable(pluginPath: string): Promise<boolean> {
    try {
        const stats = await fs.promises.stat(pluginPath);
        if (!stats.isFile())
            return false;
        await fs.promises.access(pluginPath, fs.constants.R_OK);
        return true;
    } catch {
        return false;
    }
}

export function debugExecutableSuffix(platform: NodeJS.Platform = process.platform): string {
    return platform === 'win32' ? '.exe' : '';
}

export function debugOutputPath(storageRoot: string, sourcePath: string,
    platform: NodeJS.Platform = process.platform): string {
    const source = path.resolve(sourcePath);
    const digest = crypto.createHash('sha256').update(source).digest('hex').slice(0, 16);
    const stem = path.basename(source, path.extname(source));
    return path.join(storageRoot, 'debug', digest, `${stem}${debugExecutableSuffix(platform)}`);
}

export function debugBuildArgs(filePath: string, outputPath: string): string[] {
    return ['build', filePath, '-g', '-o', outputPath];
}

export function createMobiusDebugConfiguration(program: string, cwd: string,
    name = 'Mobius: Debug Current File'): DebugConfigurationLike {
    return {
        type: 'lldb',
        request: 'launch',
        name,
        program,
        cwd,
        sourceLanguages: [MOBIUS_LANGUAGE_ID],
        expressions: 'python'
    };
}
