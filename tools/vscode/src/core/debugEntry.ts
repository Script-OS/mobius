import * as fs from 'node:fs';
import * as path from 'node:path';
import { isMobiusFilePath } from './compiler';
import { type DebugConfigurationLike, isMobiusDebugConfiguration } from './debug';

export interface DebugEntryStat {
    isFile(): boolean;
    isDirectory(): boolean;
}

export type DebugEntryStatPath = (filePath: string) => Promise<DebugEntryStat | undefined>;

export interface MobiusDebugFileEntry {
    kind: 'file';
    path: string;
    exists: boolean;
}

export interface MobiusDebugDirectoryEntry {
    kind: 'directory';
    path: string;
    implementationPath: string;
    exists: boolean;
    implementationExists: boolean;
}

export type MobiusDebugEntry = MobiusDebugFileEntry | MobiusDebugDirectoryEntry;

export type MobiusDebugEntryBuildResult =
    | { ok: true; program: string }
    | { ok: false; message: string; openSettings?: boolean };

export interface PrepareMobiusDebugConfigurationOptions {
    baseDirectory?: string;
    statPath?: DebugEntryStatPath;
    buildEntry(entry: MobiusDebugEntry): Promise<MobiusDebugEntryBuildResult>;
}

export type MobiusDebugConfigurationPreparation<T extends DebugConfigurationLike> =
    | { kind: 'unchanged'; configuration: T }
    | { kind: 'built'; configuration: T }
    | { kind: 'failed'; message: string; openSettings?: boolean };

export async function classifyMobiusDebugEntry(
    configuration: DebugConfigurationLike,
    statPath: DebugEntryStatPath = defaultDebugEntryStat,
    baseDirectory?: string
): Promise<MobiusDebugEntry | undefined> {
    if (!isMobiusDebugConfiguration(configuration))
        return undefined;
    if (typeof configuration.program !== 'string' || configuration.program.trim().length === 0)
        return undefined;

    const program = path.isAbsolute(configuration.program)
        ? configuration.program
        : path.resolve(baseDirectory ?? '.', configuration.program);

    if (isMobiusFilePath(program)) {
        const stat = await statPath(program);
        return { kind: 'file', path: program, exists: stat?.isFile() === true };
    }

    const stat = await statPath(program);
    if (stat?.isDirectory() !== true)
        return undefined;

    const implementationPath = path.join(program, `${path.basename(program)}.biu`);
    const implementationStat = await statPath(implementationPath);
    return {
        kind: 'directory',
        path: program,
        implementationPath,
        exists: true,
        implementationExists: implementationStat?.isFile() === true
    };
}

export function validateMobiusDebugEntry(entry: MobiusDebugEntry): string | undefined {
    if (!entry.exists)
        return `找不到 Mobius 调试入口：${entry.path}。`;
    if (entry.kind === 'directory' && !entry.implementationExists)
        return `当前工作区的 Package 入口无效：缺少 ${entry.implementationPath}。请将 launch.json 的 program 改为可构建的目录 module 或 .biu 文件。`;
    return undefined;
}

export async function prepareMobiusDebugConfiguration<T extends DebugConfigurationLike>(
    configuration: T,
    options: PrepareMobiusDebugConfigurationOptions
): Promise<MobiusDebugConfigurationPreparation<T>> {
    const entry = await classifyMobiusDebugEntry(
        configuration,
        options.statPath,
        options.baseDirectory
    );
    if (entry === undefined)
        return { kind: 'unchanged', configuration };

    const validationError = validateMobiusDebugEntry(entry);
    if (validationError !== undefined)
        return { kind: 'failed', message: validationError };

    try {
        const build = await options.buildEntry(entry);
        if (!build.ok)
            return {
                kind: 'failed',
                message: build.message,
                openSettings: build.openSettings
            };
        if (build.program.trim().length === 0)
            return { kind: 'failed', message: '调试构建没有返回可执行文件路径。' };
        return {
            kind: 'built',
            configuration: { ...configuration, program: build.program } as T
        };
    } catch (error) {
        return { kind: 'failed', message: errorText(error) };
    }
}

function errorText(error: unknown): string {
    return error instanceof Error ? error.message : String(error);
}

async function defaultDebugEntryStat(filePath: string): Promise<DebugEntryStat | undefined> {
    try {
        return await fs.promises.stat(filePath);
    } catch {
        return undefined;
    }
}
