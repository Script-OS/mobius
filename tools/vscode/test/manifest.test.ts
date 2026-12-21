import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs';
import * as path from 'node:path';

const EXTENSION_ROOT = path.resolve(__dirname, '..', '..');

function readJson<T>(relativePath: string): T {
    return JSON.parse(fs.readFileSync(path.join(EXTENSION_ROOT, relativePath), 'utf8')) as T;
}

test('extension identity contributes Mobius language support, debug view and commands', () => {
    const pkg = readJson<{
        displayName: string;
        engines: { vscode: string };
        activationEvents: string[];
        contributes: {
            languages: Array<{ id: string; aliases: string[]; extensions: string[]; configuration: string }>;
            breakpoints?: Array<{ language: string }>;
            grammars: Array<{ language: string; scopeName: string; path: string }>;
            commands: Array<{ command: string; title: string; icon?: string }>;
            views?: { debug?: Array<{ id: string; name: string; when?: string }> };
            menus?: { 'view/title'?: Array<{ command: string; when?: string; group?: string }> };
            configuration: { properties: Record<string, { default?: string | boolean; type?: string; description?: string; markdownDescription?: string }> };
            debuggers?: unknown[];
        };
        extensionDependencies?: string[];
    }>('package.json');

    assert.equal(pkg.displayName, 'Mobius');
    assert.equal(pkg.engines.vscode, '^1.140.0');
    const language = pkg.contributes.languages.find((candidate) => candidate.id === 'mobius');
    assert.ok(language);
    assert.ok(language.aliases.includes('Mobius'));
    assert.ok(language.extensions.includes('.biu'));
    assert.ok(fs.existsSync(path.join(EXTENSION_ROOT, language.configuration)));
    assert.ok(pkg.contributes.breakpoints?.some((entry) => entry.language === 'mobius'),
        'mobius must be contributed as a breakpoint language');

    const grammar = pkg.contributes.grammars.find((candidate) => candidate.language === 'mobius');
    assert.ok(grammar);
    assert.equal(grammar.scopeName, 'source.mobius');
    assert.ok(fs.existsSync(path.join(EXTENSION_ROOT, grammar.path)));

    const commandIds = pkg.contributes.commands.map((command) => command.command);
    assert.ok(commandIds.includes('mobius.buildCurrentFile'));
    assert.ok(commandIds.includes('mobius.runCurrentFile'));
    assert.ok(commandIds.includes('mobius.debugCurrentFile'));
    assert.ok(commandIds.includes('mobius.restartLanguageServer'));
    assert.ok(commandIds.includes('mobius.debug.showLanguageView'));
    assert.ok(commandIds.includes('mobius.debug.refreshLanguageView'));

    const languageView = pkg.contributes.views?.debug?.find((view) => view.id === 'mobius.debug.languageView');
    assert.ok(languageView);
    assert.equal(languageView.name, 'Mobius');
    assert.equal(languageView.when, 'mobius.debug.sessionActive');
    const refreshMenu = pkg.contributes.menus?.['view/title']?.find((entry) =>
        entry.command === 'mobius.debug.refreshLanguageView');
    assert.ok(refreshMenu);
    assert.equal(refreshMenu.when, 'view == mobius.debug.languageView');
    assert.equal(refreshMenu.group, 'navigation');

    const showLanguageView = pkg.contributes.configuration.properties['mobius.debug.showLanguageView'];
    assert.equal(showLanguageView.default, true);
    assert.equal(showLanguageView.type, 'boolean');
    assert.match(showLanguageView.description ?? '', /Run and Debug/);
    assert.match(showLanguageView.markdownDescription ?? '', /Show Language View/);
    assert.equal(pkg.contributes.configuration.properties['mobius.compilerPath'].default, 'biu');
    assert.equal(pkg.contributes.configuration.properties['mobius.lldb.pluginPath'].default, '');
    assert.ok(pkg.activationEvents.includes('onDebugResolve:lldb'));
    assert.ok(pkg.activationEvents.includes('onCommand:debug.addConfiguration'));
    assert.ok(!pkg.activationEvents.includes('onDebugInitialConfigurations'));
    assert.ok(!pkg.activationEvents.includes('onLanguage:jsonc'));
    assert.ok(!pkg.activationEvents.some((event) => event.startsWith('workspaceContains:')));
    assert.ok(pkg.activationEvents.includes('onCommand:mobius.debugCurrentFile'));
    assert.ok(pkg.activationEvents.includes('onCommand:mobius.debug.showLanguageView'));
    assert.ok(pkg.activationEvents.includes('onView:mobius.debug.languageView'));
    assert.ok(!(pkg.extensionDependencies ?? []).includes('vadimcn.vscode-lldb'));
    assert.equal(pkg.contributes.debuggers, undefined);
});

test('debug UI bridge source exists next to the LLDB plugin', () => {
    const lldbRoot = path.resolve(EXTENSION_ROOT, '..', '..', 'tools', 'lldb');
    assert.ok(fs.existsSync(path.join(lldbRoot, 'biu_codelldb_ui.py')));
    for (const removed of ['biu_codelldb_ui.html', 'biu_codelldb_ui.js'])
        assert.ok(!fs.existsSync(path.join(lldbRoot, removed)), `legacy asset ${removed} remains`);
});

test('TextMate grammar covers Mobius lexical categories', () => {
    const grammar = readJson<{
        name: string;
        scopeName: string;
        patterns: Array<{ include?: string }>;
        repository: Record<string, { patterns: Array<{ name?: string; match?: string; captures?: Record<string, { name: string }> }> }>;
    }>('syntaxes/mobius.tmLanguage.json');

    assert.equal(grammar.name, 'Mobius');
    assert.equal(grammar.scopeName, 'source.mobius');
    assert.ok(grammar.patterns.some((pattern) => pattern.include === '#comments'));
    assert.ok(grammar.patterns.some((pattern) => pattern.include === '#strings'));
    assert.ok(grammar.patterns.some((pattern) => pattern.include === '#numbers'));
    assert.ok(grammar.patterns.some((pattern) => pattern.include === '#decorators'));

    assert.ok(grammar.repository.comments.patterns.some((pattern) => pattern.match === '#.*$'));
    assert.equal(grammar.repository.strings.patterns.length, 2);
    assert.ok(grammar.repository.strings.patterns.some((pattern) => pattern.name === 'string.quoted.double.mobius'));
    assert.ok(grammar.repository.strings.patterns.some((pattern) => pattern.name === 'string.quoted.single.mobius'));

    const keywords = grammar.repository.keywords.patterns[0].match ?? '';
    const keywordGroup = keywords.match(/\(\?:([^)]+)\)/);
    assert.ok(keywordGroup, 'keyword regex must contain a non-capturing alternation group');
    const actualKeywords = (keywordGroup[1] ?? '').split('|').sort();
    const expectedKeywords = [
        'and', 'as', 'await', 'block', 'break', 'class', 'const', 'continue',
        'def', 'elif', 'else', 'enum', 'except', 'finally', 'for', 'from', 'if',
        'import', 'in', 'interface', 'is', 'let', 'macro', 'mixin', 'not', 'or',
        'pass', 'raise', 'ref', 'return', 'self', 'Self', 'try', 'while', 'xor',
    ].sort();
    assert.deepEqual(actualKeywords, expectedKeywords,
        'TextMate keyword rule must exactly match the reserved keyword set');

    const constants = grammar.repository.constants.patterns[0].match ?? '';
    assert.ok(constants.includes('None'));
    assert.ok(constants.includes('True'));
    assert.ok(constants.includes('False'));

    const builtinTypes = grammar.repository['builtin-types'].patterns[0].match ?? '';
    for (const type of ['Any', 'Int', 'Str', 'List', 'Dict', 'Set', 'Bool'])
        assert.ok(builtinTypes.includes(type), `builtin type ${type} is missing`);

    assert.equal(
        grammar.repository['function-declarations'].patterns[0].captures?.['2'].name,
        'entity.name.function.mobius'
    );
    assert.equal(
        grammar.repository['type-declarations'].patterns[0].captures?.['2'].name,
        'entity.name.type.mobius'
    );
    const operators = grammar.repository.operators.patterns[0].match ?? '';
    assert.ok(operators.includes('->'));
    assert.ok(operators.includes('!='));
});

test('language configuration supports Mobius comments, brackets and colon blocks', () => {
    const config = readJson<{
        comments: { lineComment: string };
        brackets: string[][];
        autoClosingPairs: Array<{ open: string; close: string }>;
        indentationRules: { increaseIndentPattern: string; decreaseIndentPattern: string };
        folding: { offSide: boolean };
    }>('language-configuration.json');

    assert.equal(config.comments.lineComment, '#');
    assert.ok(config.brackets.some(([open, close]) => open === '[' && close === ']'));
    assert.ok(config.autoClosingPairs.some((pair) => pair.open === '{' && pair.close === '}'));
    assert.ok(new RegExp(config.indentationRules.increaseIndentPattern).test('def f():'));
    assert.ok(!new RegExp(config.indentationRules.increaseIndentPattern).test('let x: Int = 1'));
    assert.ok(new RegExp(config.indentationRules.decreaseIndentPattern).test('else:'));
    assert.equal(config.folding.offSide, true);
});
