import { spawn } from 'node:child_process';
import * as vscode from 'vscode';
import { formatShellCommand } from './core/compiler';
import { errorMessage } from './vscodeErrors';

export interface CompilerRunResult {
    exitCode: number | null;
    signal: NodeJS.Signals | null;
    error?: Error;
}

export function runCompiler(compilerPath: string, args: string[], cwd: string,
    outputChannel: vscode.OutputChannel): Promise<CompilerRunResult> {
    return new Promise((resolve) => {
        outputChannel.appendLine(`> ${formatShellCommand(compilerPath, args)}`);
        outputChannel.appendLine(`  cwd: ${cwd}`);
        let settled = false;
        const finish = (result: CompilerRunResult): void => {
            if (settled)
                return;
            settled = true;
            resolve(result);
        };

        let child;
        try {
            child = spawn(compilerPath, args, {
                cwd,
                stdio: ['ignore', 'pipe', 'pipe'],
                windowsHide: true
            });
        } catch (error) {
            outputChannel.appendLine(`Mobius: ${errorMessage(error)}`);
            finish({ exitCode: null, signal: null, error: toError(error) });
            return;
        }

        child.stdout?.on('data', (chunk: Buffer | string) => {
            outputChannel.append(typeof chunk === 'string' ? chunk : chunk.toString('utf8'));
        });
        child.stderr?.on('data', (chunk: Buffer | string) => {
            outputChannel.append(typeof chunk === 'string' ? chunk : chunk.toString('utf8'));
        });
        child.on('error', (error) => {
            outputChannel.appendLine(`Mobius: ${error.message}`);
            finish({ exitCode: null, signal: null, error });
        });
        child.on('close', (code, signal) => {
            finish({ exitCode: code, signal });
        });
    });
}

function toError(error: unknown): Error {
    return error instanceof Error ? error : new Error(String(error));
}
