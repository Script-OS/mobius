import * as fs from 'node:fs';
import * as path from 'node:path';
import * as vscode from 'vscode';
import { runCompiler } from './build';
import { saveDocumentForCommand } from './core/command';
import {
    buildArgs,
    formatShellCommand,
    isCompilerFailure,
    runArgs
} from './core/compiler';
import {
    CODELLDB_EXTENSION_ID,
    LLDB_PLUGIN_SETTING,
    createMobiusDebugConfiguration,
    debugBuildArgs,
    debugOutputPath,
    isCodeLldbAvailable,
    pluginFileIsReadable
} from './core/debug';
import { isMobiusDocument } from './core/document';
import { resolveExecutable } from './core/executable';
import { resolveConfiguredPluginPath } from './debugProvider';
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
        }),
        vscode.commands.registerCommand('mobius.debugCurrentFile', async () => {
            try {
                await debugCurrentFile(context, buildOutputChannel);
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
    if (isCompilerFailure(result)) {
        await showMobiusError(
            `构建失败（${buildFailureDetail(result)}）。请查看“Mobius”输出通道。`);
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

async function debugCurrentFile(extensionContext: vscode.ExtensionContext,
    buildOutputChannel: vscode.OutputChannel): Promise<void> {
    const document = requireActiveMobiusDocument();
    await saveDocumentForCommand(document);
    if (!isCodeLldbAvailable((id) => vscode.extensions.getExtension(id))) {
        await showMobiusError(
            `缺少 CodeLLDB 扩展（${CODELLDB_EXTENSION_ID}）。请安装并启用后重试。`,
            {
                action: {
                    label: '打开扩展',
                    command: 'workbench.extensions.search',
                    args: [`@id:${CODELLDB_EXTENSION_ID}`]
                }
            }
        );
        return;
    }
    const context = documentContext(document);
    const pluginPath = resolveConfiguredPluginPath(extensionContext, context.cwd);
    if (!await pluginFileIsReadable(pluginPath)) {
        await showMobiusError(
            `找不到 Mobius LLDB 调试插件：${pluginPath}。请检查 mobius.lldb.pluginPath 设置。`,
            { openSettings: LLDB_PLUGIN_SETTING }
        );
        return;
    }
    const compiler = await resolveCompilerOrReport(context.compilerPath, context.cwd);
    if (compiler === undefined)
        return;
    const storageRoot = extensionContext.storageUri?.fsPath ??
        extensionContext.globalStorageUri.fsPath;
    const program = debugOutputPath(storageRoot, document.uri.fsPath);
    await fs.promises.mkdir(path.dirname(program), { recursive: true });
    buildOutputChannel.show(true);
    const result = await runCompiler(
        compiler,
        debugBuildArgs(document.uri.fsPath, program),
        context.cwd,
        buildOutputChannel
    );
    if (isCompilerFailure(result)) {
        await showMobiusError(
            `调试构建失败（${buildFailureDetail(result)}）。请查看“Mobius”输出通道。`);
        return;
    }
    const started = await vscode.debug.startDebugging(
        vscode.workspace.getWorkspaceFolder(document.uri),
        createMobiusDebugConfiguration(program, context.cwd) as vscode.DebugConfiguration
    );
    if (!started)
        await showMobiusError(
            '无法启动 Mobius 调试会话。请确认 CodeLLDB 已安装并启用，且调试配置有效。');
}

function requireActiveMobiusDocument(): vscode.TextDocument {
    const editor = vscode.window.activeTextEditor;
    if (editor === undefined)
        throw new Error('没有活动的编辑器。请先打开一个 .biu 文件。');
    const document = editor.document;
    if (!isMobiusDocument(document))
        throw new Error('当前文档不是 Mobius 的 .biu 文件。');
    return document;
}

function buildFailureDetail(result: { exitCode: number | null; error?: unknown }): string {
    if (result.error !== undefined)
        return errorMessage(result.error);
    return `退出码 ${result.exitCode === null ? '未知' : result.exitCode}`;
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
