import * as fs from 'node:fs';
import * as path from 'node:path';
import * as vscode from 'vscode';
import { runCompiler } from './build';
import { saveDocumentForCommand } from './core/command';
import { compilerFailureDetail, isCompilerFailure } from './core/compiler';
import { debugBuildArgs, debugOutputPath } from './core/debug';
import {
    type MobiusDebugEntry,
    type MobiusDebugEntryBuildResult
} from './core/debugEntry';
import { resolveExecutable } from './core/executable';
import { errorMessage } from './vscodeErrors';

export interface BuildMobiusDebugEntryOptions {
    storageRoot: string;
    entry: MobiusDebugEntry;
    cwd: string;
    compilerPath: string;
    outputChannel: vscode.OutputChannel;
}

export async function buildMobiusDebugEntry(
    options: BuildMobiusDebugEntryOptions
): Promise<MobiusDebugEntryBuildResult> {
    const compiler = await resolveExecutable(options.compilerPath, {
        cwd: options.cwd,
        envPath: process.env.PATH,
        platform: process.platform,
        pathext: process.env.PATHEXT
    });
    if (compiler === undefined) {
        return {
            ok: false,
            message: `找不到 Mobius 编译器「${options.compilerPath}」。请检查 mobius.compilerPath 设置。`,
            openSettings: true
        };
    }

    const saveError = await saveEntryDocument(options.entry);
    if (saveError !== undefined)
        return { ok: false, message: saveError };

    const program = debugOutputPath(options.storageRoot, options.entry.path);
    await fs.promises.mkdir(path.dirname(program), { recursive: true });
    options.outputChannel.show(true);
    const result = await runCompiler(
        compiler,
        debugBuildArgs(options.entry.path, program),
        options.cwd,
        options.outputChannel
    );
    if (isCompilerFailure(result)) {
        return {
            ok: false,
            message: `调试构建失败（${compilerFailureDetail(result)}）。请查看“Mobius”输出通道。`
        };
    }
    return { ok: true, program };
}

async function saveEntryDocument(entry: MobiusDebugEntry): Promise<string | undefined> {
    const entryDocumentPath = entry.kind === 'directory'
        ? entry.implementationPath
        : entry.path;
    const normalized = path.resolve(entryDocumentPath);
    const document = vscode.workspace.textDocuments.find((candidate) =>
        path.resolve(candidate.uri.fsPath) === normalized);
    if (document === undefined || !document.isDirty)
        return undefined;
    try {
        await saveDocumentForCommand(document);
        return undefined;
    } catch (error) {
        return `无法保存 Mobius 调试入口文档：${entryDocumentPath}（${errorMessage(error)}）。`;
    }
}
