import * as vscode from 'vscode';

export function errorMessage(error: unknown): string {
    if (error instanceof Error)
        return error.message;
    return String(error);
}

export async function showMobiusError(message: string,
    options: { openSettings?: boolean } = {}): Promise<void> {
    const openSettingsAction = '打开设置';
    const selection = options.openSettings
        ? await vscode.window.showErrorMessage(`Mobius: ${message}`, openSettingsAction)
        : await vscode.window.showErrorMessage(`Mobius: ${message}`);
    if (selection === openSettingsAction)
        await vscode.commands.executeCommand('workbench.action.openSettings', 'mobius.compilerPath');
}
