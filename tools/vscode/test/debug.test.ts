import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs';
import * as os from 'node:os';
import * as path from 'node:path';
import {
    CODELLDB_EXTENSION_ID,
    DEBUG_UI_HTML_NAME,
    DEBUG_UI_JS_NAME,
    DEBUG_UI_SCRIPT_NAME,
    type DebugConfigurationLike,
    createMobiusDebugConfiguration,
    debugBuildArgs,
    debugExecutableSuffix,
    debugOutputPath,
    debugUiResourcePaths,
    debugUiResourcesAreReadable,
    injectMobiusPlugin,
    injectMobiusUi,
    isCodeLldbAvailable,
    isMobiusDebugConfiguration,
    pluginFileIsReadable,
    pluginImportCommand,
    quoteLldbArgument,
    resolvePluginPath
} from '../src/core/debug';

test('identifies Mobius CodeLLDB configurations', () => {
    assert.equal(isMobiusDebugConfiguration({ sourceLanguages: ['mobius'] }), true);
    assert.equal(isMobiusDebugConfiguration({ sourceLanguages: ['rust', 'mobius'] }), true);
    assert.equal(isMobiusDebugConfiguration({ sourceLanguages: ['cpp'] }), false);
    assert.equal(isMobiusDebugConfiguration({ sourceLanguages: 'mobius' }), false);
    assert.equal(isMobiusDebugConfiguration({}), false);
});

test('quotes LLDB command arguments with spaces, quotes and backslashes', () => {
    assert.equal(quoteLldbArgument('/tmp/with space/biu_lldb.py'),
        '"/tmp/with space/biu_lldb.py"');
    assert.equal(quoteLldbArgument('a"b\\c'), '"a\\"b\\\\c"');
    assert.equal(pluginImportCommand('/tmp/with space/biu_lldb.py'),
        'command script import "/tmp/with space/biu_lldb.py"');
});

test('injects the plugin once and preserves user configuration', () => {
    const original = {
        sourceLanguages: ['mobius'],
        initCommands: ['# user init'],
        postRunCommands: ['# user post'],
        expressions: 'native',
        program: '/tmp/demo',
        cwd: '/tmp'
    };
    const injected = injectMobiusPlugin(original, '/tmp/plugin dir/biu_lldb.py');
    assert.notEqual(injected, original);
    assert.notEqual(injected.initCommands, original.initCommands);
    assert.deepEqual(original.initCommands, ['# user init']);
    assert.deepEqual(injected.initCommands, [
        '# user init',
        'command script import "/tmp/plugin dir/biu_lldb.py"'
    ]);
    assert.deepEqual(injected.postRunCommands, ['# user post']);
    assert.equal(injected.expressions, 'native');
    assert.equal(injected.program, '/tmp/demo');
    assert.equal(injected.cwd, '/tmp');

    const again = injectMobiusPlugin(injected, '/tmp/plugin dir/biu_lldb.py');
    assert.deepEqual(again.initCommands, injected.initCommands);
});

test('detects an existing biu_lldb import and defaults only a missing expressions setting', () => {
    const existing: DebugConfigurationLike = {
        sourceLanguages: ['mobius'],
        initCommands: ['command script import "/other/biu_lldb.py"']
    };
    const injected = injectMobiusPlugin(existing, '/tmp/plugin/biu_lldb.py');
    assert.deepEqual(injected.initCommands, existing.initCommands);
    assert.equal(injected.expressions, 'python');

    const withoutCommands = injectMobiusPlugin<DebugConfigurationLike>(
        { sourceLanguages: ['mobius'] },
        '/tmp/biu_lldb.py'
    );
    assert.deepEqual(withoutCommands.initCommands,
        ['command script import "/tmp/biu_lldb.py"']);
    assert.equal(withoutCommands.expressions, 'python');
});

test('leaves non-Mobius configurations untouched', () => {
    const original = { sourceLanguages: ['cpp'], initCommands: ['# cpp'] };
    assert.equal(injectMobiusPlugin(original, '/tmp/biu_lldb.py'), original);
});

test('resolves bundled and override plugin paths', () => {
    const bundled = '/extension/resources/lldb/biu_lldb.py';
    assert.equal(resolvePluginPath(undefined, bundled), bundled);
    assert.equal(resolvePluginPath('  ', bundled), bundled);
    assert.equal(resolvePluginPath('/opt/biu_lldb.py', bundled), '/opt/biu_lldb.py');
    assert.equal(resolvePluginPath('tools/lldb/biu_lldb.py', bundled, '/workspace'),
        path.resolve('/workspace', 'tools/lldb/biu_lldb.py'));
    assert.equal(resolvePluginPath('plugins with space/biu_lldb.py', bundled, '/work space'),
        path.resolve('/work space', 'plugins with space/biu_lldb.py'));
});

test('checks that the plugin is a readable file', async () => {
    const directory = await fs.promises.mkdtemp(path.join(os.tmpdir(), 'mobius plugin '));
    try {
        const plugin = path.join(directory, 'biu_lldb.py');
        await fs.promises.writeFile(plugin, '# plugin\n');
        assert.equal(await pluginFileIsReadable(plugin), true);
        assert.equal(await pluginFileIsReadable(directory), false);
        assert.equal(await pluginFileIsReadable(path.join(directory, 'missing.py')), false);
    } finally {
        await fs.promises.rm(directory, { recursive: true, force: true });
    }
});

test('debug output paths are isolated, stable and platform-aware', () => {
    const source = '/workspace/demo.biu';
    const first = debugOutputPath('/storage', source, 'linux');
    const second = debugOutputPath('/storage', source, 'linux');
    const other = debugOutputPath('/storage', '/workspace/other.biu', 'linux');
    assert.equal(first, second);
    assert.notEqual(first, other);
    assert.ok(first.startsWith(path.join('/storage', 'debug') + path.sep));
    assert.ok(first.endsWith(path.sep + 'demo'));
    assert.ok(!first.startsWith('/workspace'));
    assert.ok(debugOutputPath('/storage', source, 'win32').endsWith('demo.exe'));
    assert.equal(debugExecutableSuffix('linux'), '');
    assert.equal(debugExecutableSuffix('win32'), '.exe');
});

test('debug build arguments and launch configuration are explicit', () => {
    assert.deepEqual(debugBuildArgs('/workspace/demo.biu', '/storage/debug/demo'),
        ['build', '/workspace/demo.biu', '-g', '-o', '/storage/debug/demo']);
    const configuration = createMobiusDebugConfiguration('/storage/debug/demo', '/workspace');
    assert.equal(configuration.type, 'lldb');
    assert.equal(configuration.request, 'launch');
    assert.equal(configuration.name, 'Mobius: Debug Current File');
    assert.equal(configuration.program, '/storage/debug/demo');
    assert.equal(configuration.cwd, '/workspace');
    assert.deepEqual(configuration.sourceLanguages, ['mobius']);
    assert.equal(configuration.expressions, 'python');
});

test('missing CodeLLDB is detected through the extension lookup', () => {
    const requested: string[] = [];
    assert.equal(isCodeLldbAvailable((id) => {
        requested.push(id);
        return { id };
    }), true);
    assert.equal(isCodeLldbAvailable(() => undefined), false);
    assert.deepEqual(requested, [CODELLDB_EXTENSION_ID]);
});

test('injects the debug UI and auto-opens it by default', () => {
    const original = {
        sourceLanguages: ['mobius'],
        initCommands: ['# user init'],
        postRunCommands: ['# user post'],
        expressions: 'native',
        program: '/tmp/demo',
        cwd: '/tmp'
    };
    const withPlugin = injectMobiusPlugin(original, '/tmp/plugin dir/biu_lldb.py');
    const withUi = injectMobiusUi(withPlugin, '/tmp/ui dir/biu_codelldb_ui.py', true);
    assert.deepEqual(original.initCommands, ['# user init']);
    assert.deepEqual(original.postRunCommands, ['# user post']);
    assert.deepEqual(withPlugin.postRunCommands, ['# user post']);
    assert.deepEqual(withUi.initCommands, [
        '# user init',
        'command script import "/tmp/plugin dir/biu_lldb.py"',
        'command script import "/tmp/ui dir/biu_codelldb_ui.py"'
    ]);
    assert.deepEqual(withUi.postRunCommands, ['# user post', 'biu ui']);
    assert.equal(withUi.expressions, 'native');
    assert.equal(withUi.program, '/tmp/demo');
    assert.equal(withUi.cwd, '/tmp');

    const again = injectMobiusUi(withUi, '/tmp/ui dir/biu_codelldb_ui.py', true);
    assert.deepEqual(again.initCommands, withUi.initCommands);
    assert.deepEqual(again.postRunCommands, withUi.postRunCommands);
});

test('loads the debug UI without auto-open when disabled', () => {
    const original = {
        sourceLanguages: ['mobius'],
        initCommands: ['command script import "/tmp/plugin/biu_lldb.py"'],
        postRunCommands: ['# user post']
    };
    const injected = injectMobiusUi(original, '/tmp/ui/biu_codelldb_ui.py', false);
    assert.deepEqual(injected.initCommands, [
        ...original.initCommands,
        'command script import "/tmp/ui/biu_codelldb_ui.py"'
    ]);
    assert.deepEqual(injected.postRunCommands, ['# user post']);

    const withoutPost = injectMobiusUi<DebugConfigurationLike>(
        { sourceLanguages: ['mobius'] },
        '/tmp/ui/biu_codelldb_ui.py',
        false
    );
    assert.equal(Object.prototype.hasOwnProperty.call(withoutPost, 'postRunCommands'), false);
    assert.deepEqual(withoutPost.initCommands,
        ['command script import "/tmp/ui/biu_codelldb_ui.py"']);
});

test('does not inject the debug UI into non-Mobius configurations', () => {
    const original = {
        sourceLanguages: ['cpp'],
        initCommands: ['# cpp init'],
        postRunCommands: ['# cpp post']
    };
    assert.equal(injectMobiusUi(original, '/tmp/ui/biu_codelldb_ui.py', true), original);
});

test('rejects non-string postRunCommands during UI injection', () => {
    assert.throws(
        () => injectMobiusUi({ sourceLanguages: ['mobius'], postRunCommands: [123] },
            '/tmp/ui/biu_codelldb_ui.py', true),
        /postRunCommands/
    );
});

test('debug UI resources are a readable script/html/js set', async () => {
    const script = '/extension/resources/lldb/' + DEBUG_UI_SCRIPT_NAME;
    const paths = debugUiResourcePaths(script);
    assert.deepEqual(paths, [
        script,
        path.join('/extension/resources/lldb', DEBUG_UI_HTML_NAME),
        path.join('/extension/resources/lldb', DEBUG_UI_JS_NAME)
    ]);

    const directory = await fs.promises.mkdtemp(path.join(os.tmpdir(), 'mobius ui '));
    try {
        const scriptPath = path.join(directory, DEBUG_UI_SCRIPT_NAME);
        const htmlPath = path.join(directory, DEBUG_UI_HTML_NAME);
        const jsPath = path.join(directory, DEBUG_UI_JS_NAME);
        await fs.promises.writeFile(scriptPath, '# ui\n');
        await fs.promises.writeFile(htmlPath, '<html></html>\n');
        await fs.promises.writeFile(jsPath, '// ui\n');
        assert.equal(await debugUiResourcesAreReadable(scriptPath), true);
        await fs.promises.rm(jsPath);
        assert.equal(await debugUiResourcesAreReadable(scriptPath), false);
    } finally {
        await fs.promises.rm(directory, { recursive: true, force: true });
    }
});
