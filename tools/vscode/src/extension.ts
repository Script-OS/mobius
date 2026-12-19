import * as vscode from 'vscode';
import { createLanguageClientFactory } from './client';
import { registerMobiusCommands } from './commands';
import { LanguageClientLifecycle, LifecyclePhase } from './core/lifecycle';
import { COMPILER_PATH_SETTING } from './core/languageServer';
import { registerMobiusDebugProvider } from './debugProvider';
import { registerMobiusDebugView } from './debugView';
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

    registerMobiusCommands(context, buildOutput);
    context.subscriptions.push(registerMobiusDebugProvider(context));
    context.subscriptions.push(registerMobiusDebugView());
    context.subscriptions.push(
        vscode.commands.registerCommand('mobius.restartLanguageServer', async () => {
            await lifecycle.restart();
        })
    );

    context.subscriptions.push(
        vscode.workspace.onDidChangeConfiguration((event) => {
            if (event.affectsConfiguration(COMPILER_PATH_SETTING))
                void lifecycle.restart();
        }),
        vscode.workspace.onDidChangeWorkspaceFolders(() => {
            void lifecycle.restart();
        })
    );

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
