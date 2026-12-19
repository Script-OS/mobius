import * as vscode from 'vscode';
import { runCompiler } from './build';
import { saveDocumentForCommand } from './core/command';
import {
    buildArgs,
    formatShellCommand,
    isMobiusFilePath,
    runArgs
} from './core/compiler';
import { resolveExecutable } from './core/executable';
import { documentContext } from './vscodeConfig';
import { errorMessage, showMobiusError } from './vscodeErrors';

export function registerMobiusCommands(context: vscode.ExtensionContext,
    buildOutputChannel: vscode.OutputChannel): void {
    context.subscriptions.push(
        vscode.commands.registerCommand('mobius.buildCurrentFile', async () => {
            try {
                await buildCurrentFile(buildOutputChannel);
            } catch (error) {
                await showMobiusError(errorMessage(error));
            }
        }),
        vscode.commands.registerCommand('mobius.runCurrentFile', async () => {
            try {
                await runCurrentFile();
            } catch (error) {
                await showMobiusError(errorMessage(error));
            }
        })
    );
}

async function buildCurrentFile(buildOutputChannel: vscode.OutputChannel): Promise<void> {
    const document = requireActiveMobiusDocument();
    await saveDocumentForCommand(document);
    const context = documentContext(document);
    const compiler = await resolveCompilerOrReport(context.compilerPath, context.cwd);
    if (compiler === undefined)
        return;
    buildOutputChannel.show(true);
    const result = await runCompiler(
        compiler,
        buildArgs(document.uri.fsPath),
        context.cwd,
        buildOutputChannel
    );
    if (result.error !== undefined || result.exitCode !== 0) {
        const detail = result.error !== undefined
            ? errorMessage(result.error)
            : `退出码 ${result.exitCode === null ? '未知' : result.exitCode}`;
        await showMobiusError(`构建失败（${detail}）。请查看“Mobius”输出通道。`);
    }
}

async function runCurrentFile(): Promise<void> {
    const document = requireActiveMobiusDocument();
    await saveDocumentForCommand(document);
    const context = documentContext(document);
    const compiler = await resolveCompilerOrReport(context.compilerPath, context.cwd);
    if (compiler === undefined)
        return;
    const commandLine = formatShellCommand(compiler, runArgs(document.uri.fsPath));
    const terminal = vscode.window.createTerminal({
        name: 'Mobius Run',
        cwd: context.cwd
    });
    terminal.show(true);
    terminal.sendText(commandLine, true);
}

function requireActiveMobiusDocument(): vscode.TextDocument {
    const editor = vscode.window.activeTextEditor;
    if (editor === undefined)
        throw new Error('没有活动的编辑器。请先打开一个 .biu 文件。');
    const document = editor.document;
    if (document.uri.scheme !== 'file' ||
        document.languageId !== 'mobius' ||
        !isMobiusFilePath(document.uri.fsPath))
        throw new Error('当前文档不是 Mobius 的 .biu 文件。');
    return document;
}

async function resolveCompilerOrReport(compilerPath: string,
    cwd: string): Promise<string | undefined> {
    const resolved = await resolveExecutable(compilerPath, {
        cwd,
        envPath: process.env.PATH,
        platform: process.platform,
        pathext: process.env.PATHEXT
    });
    if (resolved === undefined) {
        await showMobiusError(
            `找不到 Mobius 编译器「${compilerPath}」。请检查 mobius.compilerPath 设置。`,
            { openSettings: true }
        );
        return undefined;
    }
    return resolved;
}
