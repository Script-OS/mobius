import * as vscode from 'vscode';

export interface MobiusErrorAction {
    label: string;
    command: string;
    args?: unknown[];
}

export interface ShowMobiusErrorOptions {
    openSettings?: boolean | string;
    action?: MobiusErrorAction;
}

export function errorMessage(error: unknown): string {
    if (error instanceof Error)
        return error.message;
    return String(error);
}

export async function showMobiusError(message: string,
    options: ShowMobiusErrorOptions = {}): Promise<void> {
    const action = options.action ??
        (options.openSettings
            ? {
                label: '打开设置',
                command: 'workbench.action.openSettings',
                args: [typeof options.openSettings === 'string'
                    ? options.openSettings
                    : 'mobius.compilerPath']
            }
            : undefined);
    const selection = action
        ? await vscode.window.showErrorMessage(`Mobius: ${message}`, action.label)
        : await vscode.window.showErrorMessage(`Mobius: ${message}`);
    if (action && selection === action.label)
        await vscode.commands.executeCommand(action.command, ...(action.args ?? []));
}
