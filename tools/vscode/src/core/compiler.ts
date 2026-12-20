import * as path from 'node:path';

export const DEFAULT_COMPILER = 'biu';

export function resolveCompilerPath(rawValue: string | undefined, baseDirectory?: string): string {
    const value = (rawValue ?? '').trim();
    if (value.length === 0)
        return DEFAULT_COMPILER;
    if (path.isAbsolute(value))
        return value;
    if (value.includes('/') || value.includes('\\'))
        return baseDirectory ? path.resolve(baseDirectory, value) : value;
    return value;
}

export function workingDirectoryFor(filePath: string, workspaceRoot?: string): string {
    return workspaceRoot && workspaceRoot.length > 0 ? workspaceRoot : path.dirname(filePath);
}

export function isMobiusFilePath(filePath: string): boolean {
    return path.extname(filePath).toLowerCase() === '.biu';
}

export function buildArgs(filePath: string): string[] {
    return ['build', filePath];
}

export function runArgs(filePath: string): string[] {
    return ['run', filePath];
}

export interface CompilerResultLike {
    exitCode: number | null;
    error?: unknown;
}

export function isCompilerFailure(result: CompilerResultLike): boolean {
    return result.error !== undefined || result.exitCode !== 0;
}

export function compilerFailureDetail(result: CompilerResultLike): string {
    if (result.error !== undefined)
        return result.error instanceof Error ? result.error.message : String(result.error);
    return `退出码 ${result.exitCode === null ? '未知' : result.exitCode}`;
}

export function quoteShellArg(value: string, platform: NodeJS.Platform = process.platform): string {
    if (platform === 'win32')
        return quoteWindowsArg(value);
    if (value.length === 0)
        return "''";
    if (/^[A-Za-z0-9_@%+=:,./-]+$/u.test(value))
        return value;
    return `'${value.replace(/'/g, "'\\''")}'`;
}

export function formatShellCommand(command: string, args: string[],
    platform: NodeJS.Platform = process.platform): string {
    return [command, ...args].map((value) => quoteShellArg(value, platform)).join(' ');
}

function quoteWindowsArg(value: string): string {
    if (value.length === 0)
        return '""';
    if (/^[A-Za-z0-9_@%+=:,./-]+$/u.test(value))
        return value;
    let result = '"';
    let backslashes = 0;
    for (const character of value) {
        if (character === '\\') {
            backslashes += 1;
            continue;
        }
        if (character === '"') {
            result += '\\'.repeat(backslashes * 2 + 1) + '"';
            backslashes = 0;
            continue;
        }
        result += '\\'.repeat(backslashes) + character;
        backslashes = 0;
    }
    result += '\\'.repeat(backslashes * 2) + '"';
    return result;
}
