import * as path from 'node:path';
import * as vscode from 'vscode';
import { DEFAULT_COMPILER, resolveCompilerPath, workingDirectoryFor } from './core/compiler';

export interface DocumentContext {
    cwd: string;
    compilerPath: string;
}

export function firstWorkspaceRoot(): string | undefined {
    return vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
}

export function compilerBaseDirectory(): string | undefined {
    const folder = vscode.workspace.workspaceFolders?.[0];
    if (folder)
        return folder.uri.fsPath;
    const active = vscode.window.activeTextEditor?.document;
    if (active && active.uri.scheme === 'file')
        return path.dirname(active.uri.fsPath);
    return undefined;
}

export function configuredCompilerPath(baseDirectory?: string): string {
    const configured = vscode.workspace.getConfiguration('mobius')
        .get<string>('compilerPath', DEFAULT_COMPILER);
    return resolveCompilerPath(configured, baseDirectory);
}

export function documentContext(document: vscode.TextDocument): DocumentContext {
    const filePath = document.uri.fsPath;
    const folder = vscode.workspace.getWorkspaceFolder(document.uri);
    const cwd = workingDirectoryFor(filePath, folder?.uri.fsPath);
    const configured = vscode.workspace.getConfiguration('mobius', document.uri)
        .get<string>('compilerPath', DEFAULT_COMPILER);
    return {
        cwd,
        compilerPath: resolveCompilerPath(configured, cwd)
    };
}
