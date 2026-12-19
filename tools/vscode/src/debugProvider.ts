import * as path from 'node:path';
import * as vscode from 'vscode';
import {
    LLDB_PLUGIN_SETTING,
    injectMobiusPlugin,
    isMobiusDebugConfiguration,
    pluginFileIsReadable,
    resolvePluginPath
} from './core/debug';
import { compilerBaseDirectory, firstWorkspaceRoot } from './vscodeConfig';
import { errorMessage, showMobiusError } from './vscodeErrors';

export function registerMobiusDebugProvider(context: vscode.ExtensionContext): vscode.Disposable {
    return vscode.debug.registerDebugConfigurationProvider(
        'lldb',
        new MobiusDebugConfigurationProvider(context)
    );
}

class MobiusDebugConfigurationProvider implements vscode.DebugConfigurationProvider {
    constructor(private readonly context: vscode.ExtensionContext) { }

    async resolveDebugConfiguration(folder: vscode.WorkspaceFolder | undefined,
        configuration: vscode.DebugConfiguration): Promise<vscode.DebugConfiguration | undefined> {
        if (!isMobiusDebugConfiguration(configuration))
            return configuration;
        const baseDirectory = folder?.uri.fsPath ?? firstWorkspaceRoot() ?? compilerBaseDirectory();
        const pluginPath = resolveConfiguredPluginPath(this.context, baseDirectory);
        if (!await pluginFileIsReadable(pluginPath)) {
            await showMobiusError(
                `找不到 Mobius LLDB 调试插件：${pluginPath}。请检查 mobius.lldb.pluginPath 设置。`,
                { openSettings: LLDB_PLUGIN_SETTING }
            );
            return undefined;
        }
        try {
            return injectMobiusPlugin(configuration, pluginPath) as vscode.DebugConfiguration;
        } catch (error) {
            await showMobiusError(errorMessage(error));
            return undefined;
        }
    }
}

export function resolveConfiguredPluginPath(context: vscode.ExtensionContext,
    baseDirectory?: string): string {
    const configured = vscode.workspace.getConfiguration('mobius')
        .get<string>('lldb.pluginPath', '');
    const bundled = context.asAbsolutePath(path.join('resources', 'lldb', 'biu_lldb.py'));
    return resolvePluginPath(configured, bundled, baseDirectory);
}
