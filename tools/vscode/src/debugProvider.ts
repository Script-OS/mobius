import * as path from 'node:path';
import * as vscode from 'vscode';
import {
    DEBUG_UI_HTML_NAME,
    DEBUG_UI_JS_NAME,
    DEBUG_UI_SCRIPT_NAME,
    LLDB_PLUGIN_SETTING,
    debugUiResourcesAreReadable,
    injectMobiusPlugin,
    injectMobiusUi,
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
    private readonly uiScriptPath: string;

    constructor(private readonly context: vscode.ExtensionContext) {
        this.uiScriptPath = context.asAbsolutePath(
            path.join('resources', 'lldb', DEBUG_UI_SCRIPT_NAME));
    }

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
        if (!await debugUiResourcesAreReadable(this.uiScriptPath)) {
            await showMobiusError(
                `找不到 Mobius CodeLLDB 调试界面资源：${this.uiScriptPath}。` +
                `需要同目录的 ${DEBUG_UI_SCRIPT_NAME}、${DEBUG_UI_HTML_NAME} 和 ${DEBUG_UI_JS_NAME}；` +
                '请重新构建或重新安装扩展。'
            );
            return undefined;
        }
        const showLanguageView = vscode.workspace.getConfiguration('mobius')
            .get<boolean>('debug.showLanguageView', true);
        try {
            const withPlugin = injectMobiusPlugin(configuration, pluginPath);
            return injectMobiusUi(withPlugin, this.uiScriptPath, showLanguageView) as vscode.DebugConfiguration;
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
