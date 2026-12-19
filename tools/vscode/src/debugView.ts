import * as vscode from 'vscode';
import {
    DEBUG_LANGUAGE_VIEW_ID,
    DEBUG_SESSION_ACTIVE_CONTEXT,
    REFRESH_LANGUAGE_VIEW_COMMAND,
    SELECT_LANGUAGE_FRAME_COMMAND,
    SHOW_LANGUAGE_VIEW_COMMAND,
    type DebugBridgeCommand,
    type DebugTreeNode,
    type DebugViewState,
    buildDebugBridgeExpression,
    buildDebugTree,
    createDebugViewState,
    indexDebugTree,
    isMobiusDebugSession,
    parseDebugBridgeResponse
} from './core/debugView';

interface SessionRuntime {
    session: vscode.DebugSession;
    generation: number;
    state: DebugViewState;
    stopped: boolean;
    running: boolean;
    threadId?: number;
    frameId?: number;
    pendingRefreshGeneration?: number;
    queue: Promise<void>;
}

interface DapMessage {
    type?: unknown;
    event?: unknown;
    body?: unknown;
}

const RUNNING_MESSAGE = '目标正在运行，等待暂停。';
const LOADING_MESSAGE = '正在加载 Mobius 调试视图。';

export function registerMobiusDebugView(): vscode.Disposable {
    const view = new MobiusDebugView();
    const treeView = vscode.window.createTreeView(DEBUG_LANGUAGE_VIEW_ID, {
        treeDataProvider: view,
        showCollapseAll: true
    });
    const disposables: vscode.Disposable[] = [
        view,
        treeView,
        vscode.commands.registerCommand(SHOW_LANGUAGE_VIEW_COMMAND, () => view.showLanguageView()),
        vscode.commands.registerCommand(REFRESH_LANGUAGE_VIEW_COMMAND, () => view.refreshLanguageView()),
        vscode.commands.registerCommand(SELECT_LANGUAGE_FRAME_COMMAND,
            (frameId: unknown) => view.selectLanguageFrame(frameId)),
        vscode.debug.onDidStartDebugSession((session) => view.onDidStartDebugSession(session)),
        vscode.debug.onDidTerminateDebugSession((session) => view.onDidTerminateDebugSession(session)),
        vscode.debug.onDidChangeActiveDebugSession((session) =>
            view.onDidChangeActiveDebugSession(session)),
        vscode.debug.registerDebugAdapterTrackerFactory('lldb', {
            createDebugAdapterTracker: (session) => view.createDebugAdapterTracker(session)
        }),
        treeView.onDidCollapseElement((event) => view.onDidCollapseNode(event.element))
    ];
    void vscode.commands.executeCommand('setContext', DEBUG_SESSION_ACTIVE_CONTEXT, false);
    return vscode.Disposable.from(...disposables);
}

class MobiusDebugView implements vscode.TreeDataProvider<DebugTreeNode>, vscode.Disposable {
    private readonly treeDataEmitter =
        new vscode.EventEmitter<DebugTreeNode | DebugTreeNode[] | undefined | null | void>();
    readonly onDidChangeTreeData = this.treeDataEmitter.event;

    private readonly runtimes = new Map<string, SessionRuntime>();
    private activeSession?: vscode.DebugSession;
    private activeRuntime?: SessionRuntime;
    private roots: DebugTreeNode[] = [];
    private index = new Map<string, DebugTreeNode>();
    private disposed = false;
    private activeToken = 0;
    private contextQueue: Promise<void> = Promise.resolve();

    getTreeItem(node: DebugTreeNode): vscode.TreeItem {
        const state = node.collapsible === 'expanded' ?
            vscode.TreeItemCollapsibleState.Expanded :
            node.collapsible === 'collapsed' ?
                vscode.TreeItemCollapsibleState.Collapsed :
                vscode.TreeItemCollapsibleState.None;
        const item = new vscode.TreeItem(node.label, state);
        item.id = node.id;
        item.contextValue = `mobius.debug.${node.kind}`;
        if (node.description !== undefined)
            item.description = node.description;
        if (node.tooltip !== undefined)
            item.tooltip = node.tooltip;
        if (node.kind === 'status') {
            item.iconPath = new vscode.ThemeIcon(
                node.severity === 'error' ? 'error' : 'info');
        } else if (node.kind === 'frame') {
            item.iconPath = new vscode.ThemeIcon(
                node.selected ? 'debug-stackframe-focused' : 'debug-stackframe');
            if (node.frameId !== undefined) {
                item.command = {
                    command: SELECT_LANGUAGE_FRAME_COMMAND,
                    title: 'Select Mobius Frame',
                    arguments: [node.frameId]
                };
            }
        }
        return item;
    }

    async getChildren(element?: DebugTreeNode): Promise<DebugTreeNode[]> {
        if (this.disposed || this.activeRuntime === undefined)
            return [];
        if (element === undefined)
            return this.roots;
        const current = this.index.get(element.id);
        if (current === undefined)
            return [];
        if (current.kind === 'variable' && current.collapsible === 'collapsed' &&
            current.valueReference !== undefined) {
            await this.expandValue(current);
            return this.index.get(current.id)?.children ?? [];
        }
        return current.children ?? [];
    }

    onDidStartDebugSession(session: vscode.DebugSession): void {
        if (!isMobiusDebugSession(session))
            return;
        this.activateSession(session, true);
    }

    onDidTerminateDebugSession(session: vscode.DebugSession): void {
        if (!isMobiusDebugSession(session))
            return;
        this.runtimes.delete(session.id);
        if (this.activeSession?.id !== session.id)
            return;
        const next = vscode.debug.activeDebugSession;
        if (next !== undefined && isMobiusDebugSession(next) && this.runtimes.has(next.id))
            this.activateSession(next, false);
        else
            this.deactivateSession();
    }

    onDidChangeActiveDebugSession(session: vscode.DebugSession | undefined): void {
        if (session !== undefined && isMobiusDebugSession(session))
            this.activateSession(session, false);
        else
            this.deactivateSession();
    }

    createDebugAdapterTracker(session: vscode.DebugSession): vscode.DebugAdapterTracker | undefined {
        if (!isMobiusDebugSession(session))
            return undefined;
        this.ensureRuntime(session);
        return {
            onDidSendMessage: (message: unknown) => this.onDebugAdapterMessage(session, message)
        };
    }

    onDidCollapseNode(element: DebugTreeNode): void {
        if (this.disposed || element.kind !== 'variable')
            return;
        const runtime = this.activeRuntime;
        if (runtime === undefined)
            return;
        const current = this.index.get(element.id);
        if (current === undefined || current.kind !== 'variable' ||
            current.collapsible !== 'expanded' || current.valueReference === undefined)
            return;
        const reference = current.valueReference;
        const generation = runtime.generation;
        void this.sendStateCommand(runtime, generation,
            { type: 'collapse', valueReference: reference });
    }

    async selectLanguageFrame(frameId: unknown): Promise<void> {
        if (typeof frameId !== 'number' || !Number.isSafeInteger(frameId))
            return;
        const runtime = this.activeRuntime;
        if (this.disposed || runtime === undefined || !runtime.stopped)
            return;
        await this.sendStateCommand(runtime, runtime.generation,
            { type: 'selectFrame', frameId });
    }

    async refreshLanguageView(): Promise<void> {
        const runtime = this.activeRuntime;
        if (this.disposed || runtime === undefined) {
            void vscode.window.showInformationMessage('Mobius: 当前没有活动的 Mobius 调试会话。');
            return;
        }
        if (!runtime.stopped) {
            runtime.state = createDebugViewState('running', RUNNING_MESSAGE);
            this.publish(runtime);
            return;
        }
        await this.refreshStoppedSession(runtime, runtime.generation);
    }

    async showLanguageView(): Promise<void> {
        if (this.disposed || this.activeSession === undefined) {
            void vscode.window.showInformationMessage('Mobius: 当前没有活动的 Mobius 调试会话。');
            return;
        }
        try {
            await this.setViewContext(true);
            if (this.activeSession === undefined)
                return;
            await vscode.commands.executeCommand(`${DEBUG_LANGUAGE_VIEW_ID}.focus`);
        } catch (error) {
            void vscode.window.showErrorMessage(
                `Mobius: 无法显示语言调试视图：${errorMessage(error)}`);
        }
    }

    dispose(): void {
        if (this.disposed)
            return;
        this.disposed = true;
        this.activeToken += 1;
        this.activeSession = undefined;
        this.activeRuntime = undefined;
        this.runtimes.clear();
        this.roots = [];
        this.index = new Map();
        this.treeDataEmitter.dispose();
        void this.setViewContext(false);
    }

    private activateSession(session: vscode.DebugSession, focus: boolean): void {
        if (this.disposed)
            return;
        const runtime = this.ensureRuntime(session);
        const changed = this.activeSession?.id !== session.id;
        this.activeSession = session;
        this.activeRuntime = runtime;
        this.activeToken += 1;
        const token = this.activeToken;
        if (changed)
            this.publish(runtime);
        if (runtime.stopped && runtime.state.status === 'loading')
            this.scheduleLoadStopped(runtime);
        void this.revealActiveView(session, token, focus).catch(() => undefined);
    }

    private deactivateSession(): void {
        this.activeToken += 1;
        this.activeSession = undefined;
        this.activeRuntime = undefined;
        this.roots = [];
        this.index = new Map();
        void this.setViewContext(false);
        if (!this.disposed)
            this.treeDataEmitter.fire(undefined);
    }

    private async revealActiveView(session: vscode.DebugSession, token: number,
        focus: boolean): Promise<void> {
        await this.setViewContext(true);
        if (this.disposed || this.activeToken !== token ||
            this.activeSession?.id !== session.id)
            return;
        if (!focus || !this.isAutoOpenEnabled())
            return;
        await vscode.commands.executeCommand(`${DEBUG_LANGUAGE_VIEW_ID}.focus`);
        // The command that started debugging may restore editor focus after the
        // session-start event has already handled the first focus request.
        setTimeout(() => {
            if (this.disposed || this.activeToken !== token ||
                this.activeSession?.id !== session.id || !this.isAutoOpenEnabled())
                return;
            void Promise.resolve(
                vscode.commands.executeCommand(`${DEBUG_LANGUAGE_VIEW_ID}.focus`)
            ).catch(() => undefined);
        }, 300);
    }

    private ensureRuntime(session: vscode.DebugSession): SessionRuntime {
        let runtime = this.runtimes.get(session.id);
        if (runtime === undefined) {
            runtime = {
                session,
                generation: 0,
                state: createDebugViewState('running', RUNNING_MESSAGE),
                stopped: false,
                running: true,
                queue: Promise.resolve()
            };
            this.runtimes.set(session.id, runtime);
        }
        return runtime;
    }

    private onDebugAdapterMessage(session: vscode.DebugSession, message: unknown): void {
        if (!isRecord(message) || message.type !== 'event')
            return;
        const runtime = this.runtimes.get(session.id);
        if (runtime === undefined)
            return;
        const dap = message as DapMessage;
        if (dap.event === 'stopped') {
            const body = isRecord(dap.body) ? dap.body : undefined;
            const threadId = body !== undefined && typeof body.threadId === 'number' ?
                body.threadId : undefined;
            this.onSessionStopped(runtime, threadId);
        } else if (dap.event === 'continued') {
            this.onSessionContinued(runtime);
        }
    }

    private onSessionStopped(runtime: SessionRuntime, threadId: number | undefined): void {
        if (this.disposed || this.runtimes.get(runtime.session.id) !== runtime)
            return;
        runtime.generation += 1;
        runtime.stopped = true;
        runtime.running = false;
        runtime.threadId = threadId;
        runtime.frameId = undefined;
        runtime.pendingRefreshGeneration = undefined;
        runtime.state = createDebugViewState('loading', LOADING_MESSAGE);
        if (this.activeRuntime === runtime) {
            this.publish(runtime);
            this.scheduleLoadStopped(runtime);
        }
    }

    private onSessionContinued(runtime: SessionRuntime): void {
        if (this.disposed || this.runtimes.get(runtime.session.id) !== runtime)
            return;
        runtime.generation += 1;
        runtime.stopped = false;
        runtime.running = true;
        runtime.threadId = undefined;
        runtime.frameId = undefined;
        runtime.pendingRefreshGeneration = undefined;
        runtime.state = createDebugViewState('running', RUNNING_MESSAGE);
        if (this.activeRuntime === runtime)
            this.publish(runtime);
    }

    private scheduleLoadStopped(runtime: SessionRuntime): void {
        const generation = runtime.generation;
        if (!runtime.stopped || runtime.pendingRefreshGeneration === generation)
            return;
        runtime.pendingRefreshGeneration = generation;
        void this.refreshStoppedSession(runtime, generation);
    }

    private async refreshStoppedSession(runtime: SessionRuntime, generation: number): Promise<void> {
        if (!this.isCurrent(runtime, generation))
            return;
        try {
            await this.enqueue(runtime, () => this.loadStoppedState(runtime, generation));
        } catch (error) {
            this.setRuntimeError(runtime, error, generation);
        }
    }

    private async loadStoppedState(runtime: SessionRuntime, generation: number): Promise<void> {
        if (!this.isCurrent(runtime, generation) || !runtime.stopped)
            return;
        const frameId = await this.ensureFrameId(runtime, generation);
        if (frameId === undefined || !this.isCurrent(runtime, generation))
            return;
        const state = await this.evaluateBridge(runtime.session, frameId, { type: 'refresh' });
        if (!this.isCurrent(runtime, generation))
            return;
        runtime.state = state;
        this.publish(runtime);
    }

    private async sendStateCommand(runtime: SessionRuntime, generation: number,
        command: DebugBridgeCommand): Promise<void> {
        if (!this.isCurrent(runtime, generation))
            return;
        try {
            await this.enqueue(runtime, async () => {
                if (!this.isCurrent(runtime, generation))
                    return;
                const frameId = await this.ensureFrameId(runtime, generation);
                if (frameId === undefined || !this.isCurrent(runtime, generation))
                    return;
                const state = await this.evaluateBridge(runtime.session, frameId, command);
                if (!this.isCurrent(runtime, generation))
                    return;
                runtime.state = state;
                this.publish(runtime);
            });
        } catch (error) {
            this.setRuntimeError(runtime, error, generation);
        }
    }

    private async expandValue(node: DebugTreeNode): Promise<void> {
        const runtime = this.activeRuntime;
        const reference = node.valueReference;
        if (this.disposed || runtime === undefined || reference === undefined)
            return;
        await this.sendStateCommand(runtime, runtime.generation,
            { type: 'expand', valueReference: reference });
    }

    private async ensureFrameId(runtime: SessionRuntime,
        generation: number): Promise<number | undefined> {
        if (!this.isCurrent(runtime, generation))
            return undefined;
        if (runtime.frameId !== undefined)
            return runtime.frameId;
        let threadId = runtime.threadId;
        if (threadId === undefined) {
            const threads = await runtime.session.customRequest('threads') as {
                threads?: unknown;
            };
            if (!this.isCurrent(runtime, generation))
                return undefined;
            if (Array.isArray(threads.threads)) {
                const first = threads.threads[0] as { id?: unknown } | undefined;
                if (first !== undefined && typeof first.id === 'number')
                    threadId = first.id;
            }
        }
        if (threadId === undefined)
            throw new Error('无法找到暂停的调试线程。');
        const stack = await runtime.session.customRequest('stackTrace', {
            threadId,
            startFrame: 0,
            levels: 1
        }) as { stackFrames?: unknown };
        if (!this.isCurrent(runtime, generation))
            return undefined;
        if (!Array.isArray(stack.stackFrames) || stack.stackFrames.length === 0)
            throw new Error('调试器没有返回可用于 Mobius 查询的栈帧。');
        const frame = stack.stackFrames[0] as { id?: unknown };
        if (typeof frame.id !== 'number')
            throw new Error('调试器返回的栈帧无效。');
        runtime.threadId = threadId;
        runtime.frameId = frame.id;
        return frame.id;
    }

    private async evaluateBridge(session: vscode.DebugSession, frameId: number,
        command: DebugBridgeCommand): Promise<DebugViewState> {
        const expression = buildDebugBridgeExpression(command);
        const response = await session.customRequest('evaluate', {
            expression,
            context: 'repl',
            frameId
        });
        return parseDebugBridgeResponse(response);
    }

    private enqueue<T>(runtime: SessionRuntime, task: () => Promise<T>): Promise<T> {
        const result = runtime.queue.then(task, task);
        runtime.queue = result.then(() => undefined, () => undefined);
        return result;
    }

    private setRuntimeError(runtime: SessionRuntime, error: unknown, generation: number): void {
        if (!this.isCurrent(runtime, generation))
            return;
        runtime.state = createDebugViewState('error',
            `读取 Mobius 调试视图失败：${errorMessage(error)}`);
        this.publish(runtime);
    }

    private isCurrent(runtime: SessionRuntime, generation: number): boolean {
        return !this.disposed &&
            this.runtimes.get(runtime.session.id) === runtime &&
            runtime.generation === generation;
    }

    private publish(runtime: SessionRuntime): void {
        if (this.disposed || this.activeRuntime !== runtime)
            return;
        this.roots = buildDebugTree(runtime.state, {
            generation: runtime.generation,
            sessionKey: runtime.session.id
        });
        this.index = indexDebugTree(this.roots);
        this.treeDataEmitter.fire(undefined);
    }

    private isAutoOpenEnabled(): boolean {
        return vscode.workspace.getConfiguration('mobius')
            .get<boolean>('debug.showLanguageView', true);
    }

    private setViewContext(active: boolean): Promise<void> {
        const apply = (): Promise<void> => Promise.resolve(
            vscode.commands.executeCommand('setContext', DEBUG_SESSION_ACTIVE_CONTEXT, active)
        ).then(() => undefined, () => undefined);
        this.contextQueue = this.contextQueue.then(apply, apply);
        return this.contextQueue;
    }
}

function isRecord(value: unknown): value is Record<string, unknown> {
    return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function errorMessage(error: unknown): string {
    return error instanceof Error ? error.message : String(error);
}
