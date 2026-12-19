(function () {
    'use strict';

    const vscode = typeof acquireVsCodeApi === 'function'
        ? acquireVsCodeApi()
        : { postMessage: function () { } };

    const statusElement = document.getElementById('status');
    const framesElement = document.getElementById('frames');
    const scopesElement = document.getElementById('scopes');
    const refreshButton = document.getElementById('refresh-button');

    let currentState = null;
    let lastSignature = '';
    let pendingFocus = null;

    function post(message) {
        try {
            vscode.postMessage(message);
        } catch (error) {
            // The webview may already be going away.
        }
    }

    function clearElement(element) {
        while (element.firstChild)
            element.removeChild(element.firstChild);
    }

    function makeElement(tagName, className, text) {
        const element = document.createElement(tagName);
        if (className)
            element.className = className;
        if (text !== undefined && text !== null)
            element.textContent = text;
        return element;
    }

    function addNote(container, text) {
        container.appendChild(makeElement('p', 'note', text));
    }

    function statusText(state) {
        if (state.message)
            return state.message;
        switch (state.status) {
            case 'stopped':
                return '已暂停。';
            case 'running':
                return '目标正在运行，等待暂停。';
            case 'no-target':
                return '没有活动的调试目标。';
            case 'no-process':
                return '目标进程尚未启动或已退出。';
            case 'no-frames':
                return '当前停点没有 Mobius 语言帧。';
            case 'not-stopped':
                return '目标未暂停。';
            case 'error':
                return 'Mobius 调试视图发生错误。';
            default:
                return '正在加载 Mobius 调试视图…';
        }
    }

    function renderStatus(state) {
        statusElement.textContent = statusText(state);
        let className = 'status status-' + (state.status || 'loading');
        if (state.fatal)
            className += ' status-fatal';
        statusElement.className = className;
    }

    function renderFrames(state) {
        clearElement(framesElement);
        const frames = Array.isArray(state.frames) ? state.frames : [];
        if (frames.length === 0) {
            if (state.status === 'no-frames')
                addNote(framesElement, '（没有 Mobius 语言帧）');
            else if (state.status === 'running' || state.status === 'no-target'
                || state.status === 'no-process' || state.status === 'not-stopped')
                addNote(framesElement, '（等待目标暂停）');
            else if (state.status === 'error')
                addNote(framesElement, '（无可用语言帧）');
            return;
        }
        frames.forEach(function (frame, index) {
            const button = makeElement('button',
                'frame' + (frame.selected ? ' selected' : ''));
            button.type = 'button';
            button.setAttribute('data-frame-id', String(frame.id));
            if (frame.selected)
                button.setAttribute('aria-pressed', 'true');
            if (frame.source && frame.source.path)
                button.title = frame.source.path;
            button.appendChild(makeElement('span', 'frame-marker',
                frame.selected ? '▶' : ''));
            button.appendChild(makeElement('span', 'frame-index', '#' + index));
            button.appendChild(makeElement('span', 'frame-name', frame.name || ''));
            let location = '';
            if (frame.source && frame.source.name) {
                location = frame.source.name;
                if (typeof frame.line === 'number' && frame.line > 0)
                    location += ':' + frame.line;
            } else if (typeof frame.line === 'number' && frame.line > 0) {
                location = ':' + frame.line;
            }
            button.appendChild(makeElement('span', 'frame-location', location));
            button.addEventListener('click', function () {
                pendingFocus = { kind: 'frame', id: frame.id };
                post({ type: 'selectFrame', frameId: frame.id });
            });
            framesElement.appendChild(button);
        });
    }

    function renderVariable(node, container) {
        const row = makeElement('div', 'variable-row');
        const reference = node.variablesReference;
        const expandable = Boolean(node.expandable)
            || (typeof reference === 'number' && reference > 0);
        if (expandable) {
            const disclosure = makeElement('button', 'disclosure',
                node.expanded ? '▾' : '▸');
            disclosure.type = 'button';
            disclosure.setAttribute('data-ref', String(reference));
            disclosure.setAttribute('aria-expanded', node.expanded ? 'true' : 'false');
            disclosure.setAttribute('aria-label',
                (node.expanded ? '折叠 ' : '展开 ') + (node.name || '变量'));
            disclosure.title = node.expanded ? '折叠' : '展开';
            disclosure.addEventListener('click', function () {
                pendingFocus = { kind: 'variable', reference: reference };
                if (node.expanded)
                    post({ type: 'collapse', valueReference: reference });
                else
                    post({ type: 'expand', valueReference: reference });
            });
            row.appendChild(disclosure);
        } else {
            row.appendChild(makeElement('span', 'disclosure-placeholder', ''));
        }
        const content = makeElement('div', 'variable-content');
        content.appendChild(makeElement('span', 'variable-name',
            (node.name || '') + ': '));
        content.appendChild(makeElement('span', 'variable-type',
            (node.type || '') + ' = '));
        content.appendChild(makeElement('span', 'variable-value', node.value || ''));
        row.appendChild(content);
        container.appendChild(row);

        if (node.expanded) {
            const childrenElement = makeElement('div', 'children');
            if (node.cycle) {
                addNote(childrenElement, '（循环引用）');
            } else if (!Array.isArray(node.children) || node.children.length === 0) {
                addNote(childrenElement, '（没有子值）');
            } else {
                node.children.forEach(function (child) {
                    renderVariable(child, childrenElement);
                });
            }
            container.appendChild(childrenElement);
        }
    }

    function renderScopes(state) {
        clearElement(scopesElement);
        const scopes = Array.isArray(state.scopes) ? state.scopes : [];
        if (scopes.length === 0) {
            if (state.status === 'stopped')
                addNote(scopesElement, '（当前帧没有可显示的作用域）');
            else if (state.status === 'error'
                && Array.isArray(state.frames) && state.frames.length > 0)
                addNote(scopesElement, '（无法读取变量）');
            return;
        }
        scopes.forEach(function (scope) {
            const scopeElement = makeElement('div', 'scope');
            scopeElement.appendChild(makeElement('h3', 'scope-title',
                scope.name || 'Scope'));
            const variablesElement = makeElement('div', 'variables');
            const variables = Array.isArray(scope.variables) ? scope.variables : [];
            if (variables.length === 0)
                addNote(variablesElement, '（无变量）');
            else
                variables.forEach(function (variable) {
                    renderVariable(variable, variablesElement);
                });
            scopeElement.appendChild(variablesElement);
            scopesElement.appendChild(scopeElement);
        });
    }

    function restoreFocus() {
        if (!pendingFocus)
            return;
        const target = pendingFocus;
        pendingFocus = null;
        let element = null;
        if (target.kind === 'frame') {
            element = Array.from(framesElement.querySelectorAll('.frame')).find(
                function (button) {
                    return button.getAttribute('data-frame-id') === String(target.id);
                }) || null;
        } else if (target.kind === 'variable') {
            element = Array.from(scopesElement.querySelectorAll('.disclosure')).find(
                function (button) {
                    return button.getAttribute('data-ref') === String(target.reference);
                }) || null;
        }
        if (element)
            element.focus();
    }

    function renderState(state) {
        if (!state || typeof state !== 'object')
            return;
        currentState = state;
        const signature = JSON.stringify(state);
        if (signature === lastSignature) {
            pendingFocus = null;
            return;
        }
        lastSignature = signature;
        renderStatus(state);
        renderFrames(state);
        renderScopes(state);
        restoreFocus();
    }

    window.addEventListener('message', function (event) {
        let data = event.data;
        if (typeof data === 'string') {
            try {
                data = JSON.parse(data);
            } catch (error) {
                return;
            }
        }
        renderState(data);
    });

    refreshButton.addEventListener('click', function () {
        post({ type: 'refresh' });
    });

    document.addEventListener('visibilitychange', function () {
        if (document.visibilityState === 'visible'
            && !(currentState && currentState.fatal))
            post({ type: 'refresh' });
    });

    const refreshTimer = setInterval(function () {
        if (document.visibilityState !== 'visible')
            return;
        if (currentState && currentState.fatal)
            return;
        post({ type: 'refresh' });
    }, 750);

    window.addEventListener('pagehide', function () {
        clearInterval(refreshTimer);
    });

    post({ type: 'ready' });
})();
