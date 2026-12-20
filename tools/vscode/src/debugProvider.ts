import * as path from 'node:path';
import * as vscode from 'vscode';
import {
    DEBUG_UI_SCRIPT_NAME,
    LLDB_PLUGIN_SETTING,
    debugUiScriptIsReadable,
    injectMobiusPlugin,
    injectMobiusUi,
    isMobiusDebugConfiguration,
    pluginFileIsReadable,
    resolvePluginPath
} from './core/debug';
import { prepareMobiusDebugConfiguration } from './core/debugEntry';
import { buildMobiusDebugEntry } from './debugBuild';
import {
    compilerBaseDirectory,
    configuredCompilerPath,
    firstWorkspaceRoot
} from './vscodeConfig';
import { errorMessage, showMobiusError } from './vscodeErrors';

export function registerMobiusDebugProvider(context: vscode.ExtensionContext,
    buildOutputChannel: vscode.OutputChannel): vscode.Disposable {
    return vscode.debug.registerDebugConfigurationProvider(
        'lldb',
        new MobiusDebugConfigurationProvider(context, buildOutputChannel)
    );
}

class MobiusDebugConfigurationProvider implements vscode.DebugConfigurationProvider {
    private readonly uiScriptPath: string;

    constructor(private readonly context: vscode.ExtensionContext,
        private readonly buildOutputChannel: vscode.OutputChannel) {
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
        if (!await debugUiScriptIsReadable(this.uiScriptPath)) {
            await showMobiusError(
                `找不到 Mobius 调试桥接脚本：${this.uiScriptPath}。` +
                `需要同目录的 ${DEBUG_UI_SCRIPT_NAME}；请重新构建或重新安装扩展。`
            );
            return undefined;
        }
        try {
            const withPlugin = injectMobiusPlugin(configuration, pluginPath);
            return injectMobiusUi(withPlugin, this.uiScriptPath) as vscode.DebugConfiguration;
        } catch (error) {
            await showMobiusError(errorMessage(error));
            return undefined;
        }
    }

    async resolveDebugConfigurationWithSubstitutedVariables(
        folder: vscode.WorkspaceFolder | undefined,
        configuration: vscode.DebugConfiguration,
        token?: vscode.CancellationToken
    ): Promise<vscode.DebugConfiguration | undefined> {
        if (!isMobiusDebugConfiguration(configuration))
            return configuration;
        if (token?.isCancellationRequested)
            return undefined;

        const cwd = debugWorkingDirectory(folder, configuration.cwd);
        const storageRoot = this.context.storageUri?.fsPath ??
            this.context.globalStorageUri.fsPath;
        const preparation = await prepareMobiusDebugConfiguration(configuration, {
            baseDirectory: cwd,
            buildEntry: async (entry) => buildMobiusDebugEntry({
                storageRoot,
                entry,
                cwd,
                compilerPath: configuredCompilerPath(cwd),
                outputChannel: this.buildOutputChannel
            })
        });
        if (preparation.kind === 'failed') {
            await showMobiusError(preparation.message,
                preparation.openSettings ? { openSettings: preparation.openSettings } : {});
            return undefined;
        }
        if (token?.isCancellationRequested)
            return undefined;
        return preparation.configuration as vscode.DebugConfiguration;
    }
}

function debugWorkingDirectory(folder: vscode.WorkspaceFolder | undefined,
    configuredCwd: unknown): string {
    const base = folder?.uri.fsPath ?? firstWorkspaceRoot() ??
        compilerBaseDirectory() ?? process.cwd();
    if (typeof configuredCwd === 'string' && configuredCwd.trim().length > 0)
        return path.isAbsolute(configuredCwd)
            ? configuredCwd
            : path.resolve(base, configuredCwd);
    return base;
}

export function resolveConfiguredPluginPath(context: vscode.ExtensionContext,
    baseDirectory?: string): string {
    const configured = vscode.workspace.getConfiguration('mobius')
        .get<string>('lldb.pluginPath', '');
    const bundled = context.asAbsolutePath(path.join('resources', 'lldb', 'biu_lldb.py'));
    return resolvePluginPath(configured, bundled, baseDirectory);
}
