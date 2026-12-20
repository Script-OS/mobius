import test from 'node:test';
import assert from 'node:assert/strict';
import {
    applyEdits,
    parse,
    type ParseError
} from 'jsonc-parser';
import {
    isLaunchJsonPath,
    isPositionInConfigurations,
    launchConfigurationInsertion
} from '../src/core/launchJson';
import { mobiusLaunchTemplateChoices } from '../src/core/launchTemplates';

const formattingOptions = {
    tabSize: 2,
    insertSpaces: true,
    eol: '\n'
};

function parseConfigurations(text: string): Array<{ name?: string }> {
    const errors: ParseError[] = [];
    const value = parse(text, errors, { allowTrailingComma: true });
    if (errors.length > 0)
        throw new Error(`unexpected JSONC errors: ${errors.map((error) => error.error).join(',')}`);
    return (value as { configurations?: Array<{ name?: string }> }).configurations ?? [];
}

test('recognizes launch.json paths', () => {
    assert.equal(isLaunchJsonPath('/workspace/.vscode/launch.json'), true);
    assert.equal(isLaunchJsonPath('C:\\workspace\\.vscode\\launch.json'), true);
    assert.equal(isLaunchJsonPath('/workspace/.vscode/other.json'), false);
    assert.equal(isLaunchJsonPath('/workspace/launch.jsonc'), false);
});

test('inserts a Mobius configuration into an empty configurations array', () => {
    const text = '{\n  "version": "0.2.0",\n  "configurations": []\n}\n';
    const offset = text.indexOf('[') + 1;
    const configuration = mobiusLaunchTemplateChoices()[0].configuration;
    assert.equal(isPositionInConfigurations(text, offset), true);

    const insertion = launchConfigurationInsertion(
        text,
        offset,
        configuration,
        formattingOptions
    );
    assert.ok(insertion);
    assert.equal(applyEdits(text, insertion.edits), insertion.text);
    const configurations = parseConfigurations(insertion.text);
    assert.equal(configurations.length, 1);
    assert.equal(configurations[0].name, 'Mobius: Debug File');
    assert.match(insertion.text, /"version": "0\.2\.0"/);
});

test('inserts before the first configuration and preserves comments and trailing commas', () => {
    const text = [
        '{',
        '  // top',
        '  "configurations": [',
        '    // before A',
        '    { "name": "A" },',
        '    // after A',
        '  ]',
        '}',
        ''
    ].join('\n');
    const offset = text.indexOf('// before A');
    const configuration = mobiusLaunchTemplateChoices()[1].configuration;

    assert.equal(isPositionInConfigurations(text, offset), true);
    const insertion = launchConfigurationInsertion(
        text,
        offset,
        configuration,
        formattingOptions
    );
    assert.ok(insertion);
    const configurations = parseConfigurations(insertion.text);
    assert.deepEqual(configurations.map((entry) => entry.name), [
        'Mobius: Debug Package',
        'A'
    ]);
    assert.match(insertion.text, /\/\/ before A/);
    assert.match(insertion.text, /\/\/ after A/);
    assert.match(insertion.text, /\/\/ top/);
});

test('inserts after a configuration when the cursor is inside it', () => {
    const text = [
        '{',
        '  "configurations": [',
        '    { "name": "A" }',
        '  ]',
        '}',
        ''
    ].join('\n');
    const offset = text.indexOf('"name": "A"');
    const configuration = mobiusLaunchTemplateChoices()[0].configuration;

    const insertion = launchConfigurationInsertion(
        text,
        offset,
        configuration,
        formattingOptions
    );
    assert.ok(insertion);
    assert.deepEqual(parseConfigurations(insertion.text).map((entry) => entry.name), [
        'A',
        'Mobius: Debug File'
    ]);
});

test('rejects positions outside the configurations array and invalid JSONC', () => {
    const valid = '{\n  "version": "0.2.0",\n  "configurations": []\n}\n';
    const versionOffset = valid.indexOf('"version"');
    assert.equal(isPositionInConfigurations(valid, versionOffset), false);
    assert.equal(launchConfigurationInsertion(
        valid,
        versionOffset,
        { name: 'Mobius' },
        formattingOptions
    ), undefined);

    const invalid = '{ "configurations": [ }';
    assert.equal(isPositionInConfigurations(invalid, invalid.indexOf('[') + 1), false);
    assert.equal(launchConfigurationInsertion(
        invalid,
        invalid.indexOf('[') + 1,
        { name: 'Mobius' },
        formattingOptions
    ), undefined);

    const notArray = '{ "configurations": {} }';
    assert.equal(isPositionInConfigurations(notArray, notArray.indexOf('{', 1) + 1), false);
});
