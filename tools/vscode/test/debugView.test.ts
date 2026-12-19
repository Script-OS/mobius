import test from 'node:test';
import assert from 'node:assert/strict';
import {
    REFRESH_LANGUAGE_VIEW_COMMAND,
    SELECT_LANGUAGE_FRAME_COMMAND,
    SHOW_LANGUAGE_VIEW_COMMAND,
    type DebugViewState,
    type DebugViewVariable,
    buildDebugBridgeExpression,
    buildDebugTree,
    createDebugViewState,
    formatFrameLocation,
    formatVariableSummary,
    indexDebugTree,
    isMobiusDebugSession,
    parseDebugBridgeResponse,
    parseDebugViewState
} from '../src/core/debugView';

function value(name: string, type: string, summary: string, reference = 0,
    children?: DebugViewVariable[]): DebugViewVariable {
    const variable: DebugViewVariable = {
        name,
        type,
        value: summary,
        variablesReference: reference,
        expandable: reference > 0,
        expanded: children !== undefined
    };
    if (children !== undefined)
        variable.children = children;
    return variable;
}

function sampleState(): DebugViewState {
    return {
        status: 'stopped',
        message: '',
        fatal: false,
        selectedFrameId: 1,
        frames: [
            {
                id: 1,
                name: 'biu_def$.demo$inner$0',
                source: { name: 'demo.biu', path: '/work/demo.biu' },
                line: 8,
                selected: true
            },
            {
                id: 2,
                name: 'biu_def$.demo$outer$0',
                source: { name: 'demo.biu', path: '/work/demo.biu' },
                line: 9,
                selected: false
            }
        ],
        scopes: [
            {
                name: 'Locals',
                variablesReference: 101,
                frameId: 1,
                variables: [
                    value('local_text', 'builtin.Any', '"hi"'),
                    value('xs', 'builtin.List<builtin.Int>',
                        '<builtin.List<builtin.Int> @ 0x100>', 1001, [
                            value('[0]', 'builtin.Int', '1'),
                            value('[1]', 'builtin.Int', '2')
                        ])
                ]
            },
            {
                name: 'Closure',
                variablesReference: 102,
                frameId: 1,
                variables: [
                    value('captured', 'builtin.Int', '1')
                ]
            }
        ]
    };
}

test('identifies Mobius debug sessions from their configuration', () => {
    assert.equal(isMobiusDebugSession({ configuration: { sourceLanguages: ['mobius'] } }), true);
    assert.equal(isMobiusDebugSession({ configuration: { sourceLanguages: ['rust', 'mobius'] } }), true);
    assert.equal(isMobiusDebugSession({ configuration: { sourceLanguages: ['cpp'] } }), false);
    assert.equal(isMobiusDebugSession({ configuration: { sourceLanguages: 'mobius' } }), false);
    assert.equal(isMobiusDebugSession({ configuration: null }), false);
    assert.equal(isMobiusDebugSession({}), false);
    assert.equal(isMobiusDebugSession({
        configuration: {
            initCommands: ['command script import "/ext/biu_codelldb_ui.py"']
        }
    }), true);
    assert.equal(isMobiusDebugSession({
        configuration: {
            initCommands: ['command script import "/ext/other.py"']
        }
    }), false);
});

test('exposes stable debug view command identifiers', () => {
    assert.equal(SHOW_LANGUAGE_VIEW_COMMAND, 'mobius.debug.showLanguageView');
    assert.equal(REFRESH_LANGUAGE_VIEW_COMMAND, 'mobius.debug.refreshLanguageView');
    assert.equal(SELECT_LANGUAGE_FRAME_COMMAND, 'mobius.debug.selectLanguageFrame');
});

test('builds safe /py bridge expressions for every command', () => {
    assert.equal(buildDebugBridgeExpression({ type: 'refresh' }),
        '?/py __import__(\'json\').dumps(__import__(\'biu_codelldb_ui\').extension_message("refresh"))');
    assert.equal(buildDebugBridgeExpression({ type: 'selectFrame', frameId: 2 }),
        '?/py __import__(\'json\').dumps(__import__(\'biu_codelldb_ui\').extension_message("selectFrame", frame_id=2))');
    assert.equal(buildDebugBridgeExpression({ type: 'expand', valueReference: 1001 }),
        '?/py __import__(\'json\').dumps(__import__(\'biu_codelldb_ui\').extension_message("expand", value_reference=1001))');
    assert.equal(buildDebugBridgeExpression({ type: 'collapse', valueReference: 1001 }),
        '?/py __import__(\'json\').dumps(__import__(\'biu_codelldb_ui\').extension_message("collapse", value_reference=1001))');
    assert.throws(() => buildDebugBridgeExpression({ type: 'selectFrame', frameId: 0 }), /frameId/);
    assert.throws(() => buildDebugBridgeExpression({ type: 'expand', valueReference: 1.5 }), /valueReference/);
    assert.throws(() => buildDebugBridgeExpression({ type: 'unknown' } as never), /未知/);
});

test('parses quoted and unquoted JSON bridge responses with validation', () => {
    const state = sampleState();
    const quoted = { result: JSON.stringify(JSON.stringify(state)) };
    const plain = { result: JSON.stringify(state) };
    assert.deepEqual(parseDebugBridgeResponse(quoted), state);
    assert.deepEqual(parseDebugBridgeResponse(plain), state);
    assert.throws(() => parseDebugBridgeResponse({ result: 'not json' }),
        /有效 JSON/);
    assert.throws(() => parseDebugBridgeResponse({ result: 1 }), /result/);
    assert.throws(() => parseDebugBridgeResponse({
        result: JSON.stringify({ status: 'stopped', message: '', fatal: false, scopes: [] })
    }), /frames/);
    assert.equal(parseDebugViewState(state).frames[0].name, 'biu_def$.demo$inner$0');
});

test('maps bridge state into native tree nodes with selected markers and lazy children', () => {
    const state = sampleState();
    const roots = buildDebugTree(state, { generation: 7, sessionKey: 'main' });
    assert.equal(roots.length, 3);
    assert.equal(roots[0].id, 'main:7:frames');
    assert.equal(roots[0].kind, 'frames');
    assert.equal(roots[0].collapsible, 'expanded');
    assert.equal(roots[0].children?.[0].id, 'main:7:frames:0:1');
    assert.equal(roots[0].children?.[0].label, 'biu_def$.demo$inner$0');
    assert.equal(roots[0].children?.[0].description, '#0 · demo.biu:8');
    assert.equal(roots[0].children?.[0].selected, true);
    assert.equal(roots[0].children?.[0].frameId, 1);
    assert.equal(roots[0].children?.[1].selected, false);

    assert.equal(roots[1].kind, 'scope');
    assert.equal(roots[1].label, 'Locals');
    assert.equal(roots[1].id, 'main:7:scopes:1:0');
    assert.equal(roots[1].collapsible, 'expanded');
    const locals = roots[1].children ?? [];
    assert.equal(locals.length, 2);
    assert.equal(locals[0].collapsible, 'none');
    assert.equal(locals[0].description, 'builtin.Any = "hi"');
    assert.equal(locals[1].collapsible, 'expanded');
    assert.equal(locals[1].valueReference, 1001);
    assert.deepEqual(locals[1].children?.map((child) => child.label), ['[0]', '[1]']);
    assert.equal(roots[2].label, 'Closure');
    assert.equal(roots[2].id, 'main:7:scopes:1:1');

    const index = indexDebugTree(roots);
    assert.equal(index.get('main:7:scopes:1:0:variables:1:0')?.label, '[0]');

    const nextStop = buildDebugTree(state, { generation: 8, sessionKey: 'main' });
    assert.notEqual(nextStop[0].id, roots[0].id);
    const outerSelected = { ...state, selectedFrameId: 2 };
    const outerRoots = buildDebugTree(outerSelected, { generation: 7, sessionKey: 'main' });
    assert.equal(outerRoots[1].id, 'main:7:scopes:2:0');
});

test('maps running, missing-frame and error states to status nodes', () => {
    const running = buildDebugTree(createDebugViewState('running', '目标正在运行，等待暂停。'),
        { generation: 1 });
    assert.equal(running.length, 1);
    assert.equal(running[0].kind, 'status');
    assert.equal(running[0].label, '目标正在运行，等待暂停。');
    assert.equal(running[0].severity, 'info');
    assert.equal(running[0].collapsible, 'none');

    const noFrames = buildDebugTree(createDebugViewState('no-frames', ''), { generation: 1 });
    assert.equal(noFrames[0].label, '当前停点没有 Mobius 语言帧。');

    const errorState = {
        ...sampleState(),
        status: 'error',
        message: '读取 Mobius 语言帧失败：boom'
    };
    const errorRoots = buildDebugTree(errorState, { generation: 1 });
    assert.equal(errorRoots[0].kind, 'status');
    assert.equal(errorRoots[0].severity, 'error');
    assert.equal(errorRoots[0].label, '读取 Mobius 语言帧失败：boom');
    assert.equal(errorRoots[1].kind, 'frames');
});

test('formats frame locations and variable summaries', () => {
    assert.equal(formatFrameLocation({
        id: 1, name: 'f', source: { name: 'demo.biu', path: '/work/demo.biu' },
        line: 8, selected: true
    }), 'demo.biu:8');
    assert.equal(formatFrameLocation({
        id: 1, name: 'f', source: { name: '', path: '' }, line: 0, selected: false
    }), '');
    assert.equal(formatVariableSummary(value('x', 'builtin.Int', '1')), 'builtin.Int = 1');
    assert.equal(formatVariableSummary(value('x', '', '1')), '1');
    assert.equal(formatVariableSummary(value('x', 'builtin.Int', '')), 'builtin.Int');
});
