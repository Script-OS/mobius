import * as path from 'node:path';
import {
    applyEdits,
    findNodeAtLocation,
    modify,
    parse,
    parseTree,
    type Edit,
    type FormattingOptions,
    type Node,
    type ParseError
} from 'jsonc-parser';

export interface LaunchJsonInsertion {
    edits: Edit[];
    text: string;
}

export function isLaunchJsonPath(filePath: string): boolean {
    return path.posix.basename(filePath.replace(/\\/g, '/')).toLowerCase() === 'launch.json';
}

export function isPositionInConfigurations(text: string, offset: number): boolean {
    const parsed = parseLaunchJson(text);
    if (parsed === undefined)
        return false;
    return offset > parsed.configurations.offset &&
        offset < parsed.configurations.offset + parsed.configurations.length;
}

export function launchConfigurationInsertion(
    text: string,
    offset: number,
    configuration: unknown,
    formattingOptions: FormattingOptions
): LaunchJsonInsertion | undefined {
    const parsed = parseLaunchJson(text);
    if (parsed === undefined)
        return undefined;
    const array = parsed.configurations;
    if (offset <= array.offset || offset >= array.offset + array.length)
        return undefined;

    const children = array.children ?? [];
    let index = children.length;
    for (let i = 0; i < children.length; i += 1) {
        const child = children[i];
        const start = child.offset;
        const end = child.offset + child.length;
        if (offset <= start) {
            index = i;
            break;
        }
        if (offset <= end) {
            index = i + 1;
            break;
        }
    }

    const edits = modify(text, ['configurations', index], configuration, {
        isArrayInsertion: true,
        formattingOptions
    });
    if (edits.length === 0)
        return undefined;
    const updated = applyEdits(text, edits);
    const errors: ParseError[] = [];
    parse(updated, errors, { allowTrailingComma: true });
    if (errors.length > 0)
        return undefined;
    return { edits, text: updated };
}

interface ParsedLaunchJson {
    configurations: Node;
}

function parseLaunchJson(text: string): ParsedLaunchJson | undefined {
    const errors: ParseError[] = [];
    parse(text, errors, { allowTrailingComma: true });
    if (errors.length > 0)
        return undefined;
    const root = parseTree(text);
    if (root === undefined)
        return undefined;
    const configurations = findNodeAtLocation(root, ['configurations']);
    if (configurations === undefined || configurations.type !== 'array')
        return undefined;
    return { configurations };
}
