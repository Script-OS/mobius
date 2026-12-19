import {
    isMobiusDebugConfiguration,
    type DebugConfigurationLike
} from './debug';

export const DEBUG_LANGUAGE_VIEW_ID = 'mobius.debug.languageView';
export const DEBUG_SESSION_ACTIVE_CONTEXT = 'mobius.debug.sessionActive';
export const SHOW_LANGUAGE_VIEW_COMMAND = 'mobius.debug.showLanguageView';
export const REFRESH_LANGUAGE_VIEW_COMMAND = 'mobius.debug.refreshLanguageView';
export const SELECT_LANGUAGE_FRAME_COMMAND = 'mobius.debug.selectLanguageFrame';

const DEBUG_BRIDGE_MODULE = 'biu_codelldb_ui';

export type DebugBridgeCommand =
    | { type: 'refresh' }
    | { type: 'selectFrame'; frameId: number }
    | { type: 'expand'; valueReference: number }
    | { type: 'collapse'; valueReference: number };

export interface DebugViewSource {
    name: string;
    path: string;
}

export interface DebugViewFrame {
    id: number;
    name: string;
    source: DebugViewSource;
    line: number;
    selected: boolean;
}

export interface DebugViewVariable {
    name: string;
    type: string;
    value: string;
    variablesReference: number;
    expandable: boolean;
    expanded: boolean;
    children?: DebugViewVariable[];
    cycle?: boolean;
}

export interface DebugViewScope {
    name: string;
    variablesReference: number;
    frameId: number | null;
    variables: DebugViewVariable[];
}

export interface DebugViewState {
    status: string;
    message: string;
    fatal: boolean;
    frames: DebugViewFrame[];
    selectedFrameId: number | null;
    scopes: DebugViewScope[];
}

export type DebugTreeNodeKind = 'status' | 'frames' | 'frame' | 'scope' | 'variable';
export type DebugTreeNodeCollapsible = 'expanded' | 'collapsed' | 'none';
export type DebugTreeNodeSeverity = 'info' | 'error';

export interface DebugTreeNode {
    id: string;
    kind: DebugTreeNodeKind;
    label: string;
    description?: string;
    tooltip?: string;
    collapsible: DebugTreeNodeCollapsible;
    severity?: DebugTreeNodeSeverity;
    selected?: boolean;
    frameId?: number;
    valueReference?: number;
    expandable?: boolean;
    expanded?: boolean;
    children?: DebugTreeNode[];
}

export interface DebugSessionLike {
    configuration?: unknown;
}

export function isMobiusDebugSession(session: DebugSessionLike): boolean {
    const configuration = session.configuration;
    if (configuration === null || typeof configuration !== 'object')
        return false;
    const debugConfiguration = configuration as DebugConfigurationLike;
    return isMobiusDebugConfiguration(debugConfiguration) ||
        hasMobiusBridgeImport(debugConfiguration);
}

function hasMobiusBridgeImport(configuration: DebugConfigurationLike): boolean {
    return Array.isArray(configuration.initCommands) &&
        configuration.initCommands.some((command) =>
            typeof command === 'string' &&
            /command\s+script\s+import\b/.test(command) &&
            command.includes('biu_codelldb_ui'));
}

export function createDebugViewState(status: string, message = '',
    fatal = false): DebugViewState {
    return {
        status,
        message,
        fatal,
        frames: [],
        selectedFrameId: null,
        scopes: []
    };
}

export function buildDebugBridgeExpression(command: DebugBridgeCommand): string {
    const typeLiteral = JSON.stringify(command.type);
    const call = (args: string): string =>
        `?/py __import__('json').dumps(__import__('${DEBUG_BRIDGE_MODULE}').extension_message(${args}))`;
    switch (command.type) {
        case 'refresh':
            return call(typeLiteral);
        case 'selectFrame':
            return call(`${typeLiteral}, frame_id=${positiveInteger(command.frameId, 'frameId')}`);
        case 'expand':
            return call(`${typeLiteral}, value_reference=${positiveInteger(command.valueReference, 'valueReference')}`);
        case 'collapse':
            return call(`${typeLiteral}, value_reference=${positiveInteger(command.valueReference, 'valueReference')}`);
        default:
            throw new Error(`未知的 Mobius 调试桥接命令：${String((command as { type?: unknown }).type)}`);
    }
}

export function parseDebugBridgeResponse(response: unknown): DebugViewState {
    if (!isRecord(response) || typeof response.result !== 'string')
        throw new Error('调试桥接响应缺少 result 字符串。');
    let parsed: unknown;
    try {
        parsed = JSON.parse(response.result);
        if (typeof parsed === 'string')
            parsed = JSON.parse(parsed);
    } catch (error) {
        throw new Error(`调试桥接响应不是有效 JSON：${errorMessage(error)}`);
    }
    return parseDebugViewState(parsed);
}

export function parseDebugViewState(raw: unknown): DebugViewState {
    if (!isRecord(raw))
        throw new Error('调试桥接状态必须是对象。');
    const status = requireString(raw.status, 'status');
    const message = requireString(raw.message, 'message');
    const fatal = requireBoolean(raw.fatal, 'fatal');
    if (!Array.isArray(raw.frames))
        throw new Error('调试桥接状态缺少 frames 数组。');
    if (!Array.isArray(raw.scopes))
        throw new Error('调试桥接状态缺少 scopes 数组。');
    const selectedFrameId = raw.selectedFrameId === null || raw.selectedFrameId === undefined ?
        null : requireNumber(raw.selectedFrameId, 'selectedFrameId');
    return {
        status,
        message,
        fatal,
        frames: raw.frames.map((frame, index) => parseFrame(frame, `frames[${index}]`)),
        selectedFrameId,
        scopes: raw.scopes.map((scope, index) => parseScope(scope, `scopes[${index}]`))
    };
}

export function buildDebugTree(state: DebugViewState,
    options: { generation: number; sessionKey?: string }): DebugTreeNode[] {
    if (!Number.isSafeInteger(options.generation))
        throw new Error('调试视图 generation 必须是整数。');
    const sessionKey = options.sessionKey ?? 'session';
    const prefix = `${sessionKey}:${options.generation}`;
    const roots: DebugTreeNode[] = [];

    if (state.status !== 'stopped' || state.message.length > 0) {
        const label = state.message || statusMessage(state.status);
        roots.push({
            id: `${prefix}:status`,
            kind: 'status',
            label,
            tooltip: label,
            collapsible: 'none',
            severity: state.status === 'error' ? 'error' : 'info'
        });
    }

    if (state.frames.length > 0) {
        const framesId = `${prefix}:frames`;
        roots.push({
            id: framesId,
            kind: 'frames',
            label: '语言帧',
            collapsible: 'expanded',
            children: state.frames.map((frame, index) => frameNode(frame, index, framesId))
        });
    }

    const selectedKey = state.selectedFrameId === null ? 'none' : String(state.selectedFrameId);
    for (const [scopeIndex, scope] of state.scopes.entries()) {
        const scopeId = `${prefix}:scopes:${selectedKey}:${scopeIndex}`;
        const variables = scope.variables.map((variable, index) =>
            variableNode(variable, `${scopeId}:variables:${index}`));
        roots.push({
            id: scopeId,
            kind: 'scope',
            label: scope.name,
            tooltip: scope.name,
            collapsible: variables.length > 0 ? 'expanded' : 'none',
            children: variables.length > 0 ? variables : undefined
        });
    }

    return roots;
}

export function indexDebugTree(nodes: DebugTreeNode[]): Map<string, DebugTreeNode> {
    const index = new Map<string, DebugTreeNode>();
    const visit = (node: DebugTreeNode): void => {
        index.set(node.id, node);
        for (const child of node.children ?? [])
            visit(child);
    };
    for (const node of nodes)
        visit(node);
    return index;
}

export function formatFrameLocation(frame: DebugViewFrame): string {
    if (frame.source.name && frame.line > 0)
        return `${frame.source.name}:${frame.line}`;
    if (frame.source.name)
        return frame.source.name;
    if (frame.line > 0)
        return String(frame.line);
    return '';
}

export function formatVariableSummary(variable: DebugViewVariable): string {
    if (variable.type && variable.value)
        return `${variable.type} = ${variable.value}`;
    return variable.value || variable.type;
}

function frameNode(frame: DebugViewFrame, index: number, framesId: string): DebugTreeNode {
    const location = formatFrameLocation(frame);
    const description = location.length > 0 ? `#${index} · ${location}` : `#${index}`;
    const source = frame.source.path || frame.source.name;
    const tooltip = source.length > 0 ?
        `${frame.name}\n${source}${frame.line > 0 ? `:${frame.line}` : ''}` : frame.name;
    return {
        id: `${framesId}:${index}:${frame.id}`,
        kind: 'frame',
        label: frame.name,
        description,
        tooltip,
        collapsible: 'none',
        selected: frame.selected,
        frameId: frame.id
    };
}

function variableNode(variable: DebugViewVariable, id: string): DebugTreeNode {
    const summary = formatVariableSummary(variable);
    const children = variable.children?.map((child, index) =>
        variableNode(child, `${id}:${index}`));
    return {
        id,
        kind: 'variable',
        label: variable.name,
        description: summary.length > 0 ? summary : undefined,
        tooltip: summary.length > 0 ? `${variable.name}: ${summary}` : variable.name,
        collapsible: !variable.expandable ? 'none' :
            variable.expanded ? 'expanded' : 'collapsed',
        valueReference: variable.variablesReference > 0 ?
            variable.variablesReference : undefined,
        expandable: variable.expandable,
        expanded: variable.expanded,
        children
    };
}

function parseFrame(raw: unknown, label: string): DebugViewFrame {
    if (!isRecord(raw))
        throw new Error(`${label} 必须是对象。`);
    if (!isRecord(raw.source))
        throw new Error(`${label}.source 必须是对象。`);
    return {
        id: requireNumber(raw.id, `${label}.id`),
        name: requireString(raw.name, `${label}.name`),
        source: {
            name: requireString(raw.source.name, `${label}.source.name`),
            path: requireString(raw.source.path, `${label}.source.path`)
        },
        line: requireNumber(raw.line, `${label}.line`),
        selected: requireBoolean(raw.selected, `${label}.selected`)
    };
}

function parseScope(raw: unknown, label: string): DebugViewScope {
    if (!isRecord(raw))
        throw new Error(`${label} 必须是对象。`);
    if (!Array.isArray(raw.variables))
        throw new Error(`${label}.variables 必须是数组。`);
    const frameId = raw.frameId === null || raw.frameId === undefined ?
        null : requireNumber(raw.frameId, `${label}.frameId`);
    return {
        name: requireString(raw.name, `${label}.name`),
        variablesReference: requireNumber(raw.variablesReference, `${label}.variablesReference`),
        frameId,
        variables: raw.variables.map((variable, index) =>
            parseVariable(variable, `${label}.variables[${index}]`))
    };
}

function parseVariable(raw: unknown, label: string): DebugViewVariable {
    if (!isRecord(raw))
        throw new Error(`${label} 必须是对象。`);
    if (raw.children !== undefined && !Array.isArray(raw.children))
        throw new Error(`${label}.children 必须是数组。`);
    if (raw.cycle !== undefined && typeof raw.cycle !== 'boolean')
        throw new Error(`${label}.cycle 必须是布尔值。`);
    const children = raw.children === undefined ? undefined :
        raw.children.map((child, index) => parseVariable(child, `${label}.children[${index}]`));
    const variable: DebugViewVariable = {
        name: requireString(raw.name, `${label}.name`),
        type: requireString(raw.type, `${label}.type`),
        value: requireString(raw.value, `${label}.value`),
        variablesReference: requireNumber(raw.variablesReference, `${label}.variablesReference`),
        expandable: requireBoolean(raw.expandable, `${label}.expandable`),
        expanded: requireBoolean(raw.expanded, `${label}.expanded`)
    };
    if (children !== undefined)
        variable.children = children;
    if (raw.cycle !== undefined)
        variable.cycle = raw.cycle;
    return variable;
}

function statusMessage(status: string): string {
    switch (status) {
        case 'loading':
            return '正在加载 Mobius 调试视图。';
        case 'running':
            return '目标正在运行，等待暂停。';
        case 'no-target':
            return '没有活动的调试目标。';
        case 'no-process':
            return '目标进程尚未启动或已退出。';
        case 'not-stopped':
            return '目标未暂停。';
        case 'no-frames':
            return '当前停点没有 Mobius 语言帧。';
        case 'error':
            return '查询 Mobius 调试数据失败。';
        case 'stopped':
            return '';
        default:
            return `状态：${status}`;
    }
}

function positiveInteger(value: unknown, label: string): number {
    if (typeof value !== 'number' || !Number.isSafeInteger(value) || value <= 0)
        throw new Error(`${label} 必须是正整数。`);
    return value;
}

function isRecord(value: unknown): value is Record<string, unknown> {
    return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function requireString(value: unknown, label: string): string {
    if (typeof value !== 'string')
        throw new Error(`${label} 必须是字符串。`);
    return value;
}

function requireBoolean(value: unknown, label: string): boolean {
    if (typeof value !== 'boolean')
        throw new Error(`${label} 必须是布尔值。`);
    return value;
}

function requireNumber(value: unknown, label: string): number {
    if (typeof value !== 'number' || !Number.isFinite(value))
        throw new Error(`${label} 必须是数字。`);
    return value;
}

function errorMessage(error: unknown): string {
    return error instanceof Error ? error.message : String(error);
}
