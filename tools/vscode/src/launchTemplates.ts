import * as path from 'node:path';
import * as vscode from 'vscode';
import type { FormattingOptions } from 'jsonc-parser';
import {
    isLaunchJsonPath,
    isPositionInConfigurations,
    launchConfigurationInsertion
} from './core/launchJson';
import {
    mobiusLaunchTemplateByKind,
    mobiusLaunchTemplateChoices
} from './core/launchTemplates';
import {
    MobiusWorkspaceAvailability,
    type MobiusWorkspaceProbe
} from './core/workspaceAvailability';
import { errorMessage, showMobiusError } from './vscodeErrors';

const INSERT_LAUNCH_CONFIGURATION_COMMAND = 'mobius.debug.insertLaunchConfiguration';

export function createMobiusWorkspaceAvailability(
    context: vscode.ExtensionContext
): MobiusWorkspaceAvailability {
    const findFolder = (key: string): vscode.WorkspaceFolder | undefined =>
        vscode.workspace.workspaceFolders?.find((folder) => folder.uri.toString() === key);
    const probe: MobiusWorkspaceProbe = {
        async hasBiuFiles(key) {
            const folder = findFolder(key);
            if (folder === undefined)
                return false;
            try {
                const files = await vscode.workspace.findFiles(
                    new vscode.RelativePattern(folder, '**/*.biu'),
                    '**/node_modules/**',
                    1
                );
                return files.length > 0;
            } catch {
                return false;
            }
        },
        async hasPackageYaml(key) {
            const folder = findFolder(key);
            if (folder === undefined)
                return false;
            try {
                const stat = await vscode.workspace.fs.stat(
                    vscode.Uri.joinPath(folder.uri, 'package.yaml'));
                return stat.type === vscode.FileType.File;
            } catch {
                return false;
            }
        }
    };
    const availability = new MobiusWorkspaceAvailability(probe);
    const invalidate = (files: readonly vscode.Uri[]): void => {
        if (files.some(isMobiusWorkspaceMarker))
            availability.clear();
    };

    context.subscriptions.push(
        vscode.workspace.onDidChangeWorkspaceFolders(() => availability.clear()),
        vscode.workspace.onDidCreateFiles((event) => invalidate(event.files)),
        vscode.workspace.onDidDeleteFiles((event) => invalidate(event.files)),
        vscode.workspace.onDidRenameFiles((event) => invalidate(
            event.files.flatMap((file) => [file.oldUri, file.newUri])
        ))
    );
    return availability;
}

export function registerMobiusLaunchTemplates(
    context: vscode.ExtensionContext,
    availability: MobiusWorkspaceAvailability
): void {
    context.subscriptions.push(
        vscode.commands.registerCommand(INSERT_LAUNCH_CONFIGURATION_COMMAND,
            async (documentUri: unknown, line: unknown, character: unknown,
                templateKind: unknown) => {
                try {
                    await insertMobiusLaunchConfiguration(
                        availability,
                        documentUri,
                        line,
                        character,
                        templateKind
                    );
                } catch (error) {
                    await showMobiusError(errorMessage(error));
                }
            }),
        vscode.languages.registerCompletionItemProvider(
            ['json', 'jsonc'],
            new MobiusLaunchCompletionProvider(availability)
        )
    );
}

class MobiusLaunchCompletionProvider implements vscode.CompletionItemProvider {
    constructor(private readonly availability: MobiusWorkspaceAvailability) {}

    async provideCompletionItems(
        document: vscode.TextDocument,
        position: vscode.Position,
        token: vscode.CancellationToken
    ): Promise<vscode.CompletionItem[]> {
        if (token.isCancellationRequested || !isLaunchJsonPath(document.uri.fsPath))
            return [];
        const folder = vscode.workspace.getWorkspaceFolder(document.uri);
        if (folder === undefined)
            return [];
        if (!await this.availability.isMobiusWorkspace(folder.uri.toString()))
            return [];
        if (token.isCancellationRequested)
            return [];
        if (!isPositionInConfigurations(document.getText(), document.offsetAt(position)))
            return [];

        return mobiusLaunchTemplateChoices().map((choice) => {
            const item = new vscode.CompletionItem(
                choice.label,
                vscode.CompletionItemKind.Snippet
            );
            item.detail = choice.description;
            item.documentation = new vscode.MarkdownString(
                `直接插入 \`${choice.label}\` 到 \`launch.json\`。`
            );
            item.insertText = '';
            item.range = new vscode.Range(position, position);
            item.command = {
                command: INSERT_LAUNCH_CONFIGURATION_COMMAND,
                title: `插入 ${choice.label}`,
                arguments: [
                    document.uri.toString(),
                    position.line,
                    position.character,
                    choice.kind
                ]
            };
            return item;
        });
    }
}

async function insertMobiusLaunchConfiguration(
    availability: MobiusWorkspaceAvailability,
    documentUri: unknown,
    line: unknown,
    character: unknown,
    templateKind: unknown
): Promise<void> {
    if (typeof documentUri !== 'string' ||
        typeof line !== 'number' ||
        typeof character !== 'number') {
        await showMobiusError('无法插入 Mobius 调试配置：缺少 launch.json 位置信息。');
        return;
    }
    const document = vscode.workspace.textDocuments.find((candidate) =>
        candidate.uri.toString() === documentUri);
    if (document === undefined || document.isClosed) {
        await showMobiusError('无法插入 Mobius 调试配置：找不到目标 launch.json 文档。');
        return;
    }
    if (!isLaunchJsonPath(document.uri.fsPath)) {
        await showMobiusError('无法插入 Mobius 调试配置：当前文档不是 launch.json。');
        return;
    }
    const folder = vscode.workspace.getWorkspaceFolder(document.uri);
    if (folder === undefined ||
        !await availability.isMobiusWorkspace(folder.uri.toString())) {
        await showMobiusError('当前工作区不包含 Mobius 源文件，无法插入 Mobius 调试配置。');
        return;
    }
    const offset = document.offsetAt(new vscode.Position(line, character));
    if (!isPositionInConfigurations(document.getText(), offset)) {
        await showMobiusError(
            '无法插入 Mobius 调试配置：光标不在 launch.json 的 configurations 数组中。');
        return;
    }

    const template = mobiusLaunchTemplateByKind(templateKind);
    if (template === undefined) {
        await showMobiusError('无法插入 Mobius 调试配置：未知模板类型。');
        return;
    }

    const current = vscode.workspace.textDocuments.find((candidate) =>
        candidate.uri.toString() === documentUri);
    if (current === undefined || current.isClosed) {
        await showMobiusError('无法插入 Mobius 调试配置：launch.json 已关闭。');
        return;
    }
    const insertion = launchConfigurationInsertion(
        current.getText(),
        offset,
        template.configuration,
        formattingOptionsForDocument(current)
    );
    if (insertion === undefined) {
        await showMobiusError(
            '无法插入 Mobius 调试配置：launch.json 的内容已变化，请重试。');
        return;
    }

    const edit = new vscode.WorkspaceEdit();
    for (const change of insertion.edits) {
        edit.replace(
            current.uri,
            new vscode.Range(
                current.positionAt(change.offset),
                current.positionAt(change.offset + change.length)
            ),
            change.content
        );
    }
    if (!await vscode.workspace.applyEdit(edit))
        await showMobiusError('无法更新 launch.json。');
}

function formattingOptionsForDocument(
    document: vscode.TextDocument
): FormattingOptions {
    const editor = vscode.window.activeTextEditor;
    const options = editor?.document === document ? editor.options : undefined;
    return {
        insertSpaces: typeof options?.insertSpaces === 'boolean'
            ? options.insertSpaces
            : true,
        tabSize: typeof options?.tabSize === 'number' ? options.tabSize : 4,
        eol: document.eol === vscode.EndOfLine.CRLF ? '\r\n' : '\n'
    };
}

function isMobiusWorkspaceMarker(uri: vscode.Uri): boolean {
    const name = path.posix.basename(uri.path).toLowerCase();
    return name.endsWith('.biu') || name === 'package.yaml';
}
