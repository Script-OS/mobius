import * as vscode from 'vscode';
import { createLanguageClientFactory } from './client';
import { registerMobiusCommands } from './commands';
import { LanguageClientLifecycle, LifecyclePhase } from './core/lifecycle';
import { COMPILER_PATH_SETTING } from './core/languageServer';
import { isMobiusDocument } from './core/document';
import { registerMobiusDebugProvider } from './debugProvider';
import { registerMobiusDebugView } from './debugView';
import {
    createMobiusWorkspaceAvailability,
    registerMobiusLaunchTemplates
} from './launchTemplates';
import { compilerBaseDirectory, configuredCompilerPath } from './vscodeConfig';
import { errorMessage, showMobiusError } from './vscodeErrors';

export function activate(context: vscode.ExtensionContext): void {
    const languageServerOutput = vscode.window.createOutputChannel('Mobius Language Server', { log: true });
    const buildOutput = vscode.window.createOutputChannel('Mobius');
    context.subscriptions.push(languageServerOutput, buildOutput);

    if ((vscode.workspace.workspaceFolders?.length ?? 0) > 1) {
        languageServerOutput.appendLine(
            'Mobius 语言服务器首版只支持单根工作区，当前使用第一个工作区根。');
    }

    const lifecycle = new LanguageClientLifecycle(
        createLanguageClientFactory(languageServerOutput),
        (phase, error) => reportLifecycleError(phase, error, languageServerOutput)
    );
    context.subscriptions.push({
        dispose: () => {
            void lifecycle.dispose();
        }
    });

    const workspaceAvailability = createMobiusWorkspaceAvailability(context);
    registerMobiusCommands(context, buildOutput);
    context.subscriptions.push(registerMobiusDebugProvider(context, buildOutput));
    registerMobiusLaunchTemplates(context, workspaceAvailability);
    context.subscriptions.push(registerMobiusDebugView());
    context.subscriptions.push(
        vscode.commands.registerCommand('mobius.restartLanguageServer', async () => {
            await lifecycle.restart();
        })
    );

    const hasOpenMobiusDocument = (): boolean =>
        vscode.workspace.textDocuments.some(isMobiusDocument);

    context.subscriptions.push(
        vscode.workspace.onDidOpenTextDocument((document) => {
            if (isMobiusDocument(document))
                void lifecycle.start();
        }),
        vscode.workspace.onDidChangeConfiguration((event) => {
            if (event.affectsConfiguration(COMPILER_PATH_SETTING) && hasOpenMobiusDocument())
                void lifecycle.restart();
        }),
        vscode.workspace.onDidChangeWorkspaceFolders(() => {
            if (hasOpenMobiusDocument())
                void lifecycle.restart();
        })
    );

    if (hasOpenMobiusDocument())
        void lifecycle.start();
}

function reportLifecycleError(phase: LifecyclePhase, error: unknown,
    languageServerOutput: vscode.LogOutputChannel): void {
    const detail = errorMessage(error);
    if (phase === 'stop' || phase === 'dispose') {
        languageServerOutput.appendLine(`语言服务器 ${phase} 失败：${detail}`);
        return;
    }
    const compilerPath = configuredCompilerPath(compilerBaseDirectory());
    const message = `语言服务器启动失败（${compilerPath}）：${detail}。请检查 mobius.compilerPath 设置。`;
    languageServerOutput.appendLine(message);
    void showMobiusError(message, { openSettings: true });
}
