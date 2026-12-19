import * as vscode from 'vscode';
import {
    LanguageClient,
    LanguageClientOptions,
    ServerOptions
} from 'vscode-languageclient/node';
import { ManagedClient } from './core/lifecycle';
import { createLanguageServerLaunchSpec } from './core/languageServer';
import { compilerBaseDirectory, configuredCompilerPath, firstWorkspaceRoot } from './vscodeConfig';

export function createLanguageClientFactory(
    outputChannel: vscode.LogOutputChannel): () => ManagedClient {
    return () => {
        const workspaceRoot = firstWorkspaceRoot();
        const workspaceFolder = vscode.workspace.workspaceFolders?.[0];
        const compilerPath = configuredCompilerPath(compilerBaseDirectory());
        const launch = createLanguageServerLaunchSpec(compilerPath, workspaceRoot);
        // Leave transport unset: Executable defaults to stdio without adding a
        // `--stdio` argument, and `biu ls` accepts no arguments.
        const serverOptions: ServerOptions = {
            command: launch.command,
            args: launch.args,
            options: launch.cwd ? { cwd: launch.cwd } : undefined
        };
        const clientOptions: LanguageClientOptions = {
            documentSelector: [{ scheme: 'file', language: 'mobius' }],
            outputChannel,
            workspaceFolder
        };
        const client = new LanguageClient(
            'mobius-language-server',
            'Mobius Language Server',
            serverOptions,
            clientOptions
        );
        return {
            start: () => client.start(),
            stop: () => client.stop(),
            dispose: async () => { await client.dispose(); }
        };
    };
}
