import test from 'node:test';
import assert from 'node:assert/strict';
import {
    MOBIUS_DEBUG_FILE_TEMPLATE_NAME,
    MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME,
    mobiusLaunchTemplateByKind,
    mobiusLaunchTemplateChoices
} from '../src/core/launchTemplates';

test('Mobius launch templates generate standard CodeLLDB launch configurations', () => {
    const choices = mobiusLaunchTemplateChoices();
    assert.deepEqual(choices.map((choice) => choice.label), [
        MOBIUS_DEBUG_FILE_TEMPLATE_NAME,
        MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME
    ]);

    const file = choices.find((choice) => choice.kind === 'file');
    assert.ok(file);
    assert.deepEqual(file.configuration, {
        name: 'Mobius: Debug File',
        type: 'lldb',
        request: 'launch',
        program: '${file}',
        cwd: '${workspaceFolder}',
        sourceLanguages: ['mobius']
    });

    const packageChoice = choices.find((choice) => choice.kind === 'package');
    assert.ok(packageChoice);
    assert.deepEqual(packageChoice.configuration, {
        name: 'Mobius: Debug Package',
        type: 'lldb',
        request: 'launch',
        program: '${workspaceFolder}',
        cwd: '${workspaceFolder}',
        sourceLanguages: ['mobius']
    });
});

test('Mobius launch templates resolve by kind', () => {
    const file = mobiusLaunchTemplateByKind('file');
    assert.ok(file);
    assert.equal(file.kind, 'file');
    assert.equal(file.label, MOBIUS_DEBUG_FILE_TEMPLATE_NAME);
    assert.equal(file.configuration.program, '${file}');

    const packageChoice = mobiusLaunchTemplateByKind('package');
    assert.ok(packageChoice);
    assert.equal(packageChoice.kind, 'package');
    assert.equal(packageChoice.label, MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME);
    assert.equal(packageChoice.configuration.program, '${workspaceFolder}');
});

test('unknown Mobius launch template kinds are rejected', () => {
    assert.equal(mobiusLaunchTemplateByKind('unknown'), undefined);
    assert.equal(mobiusLaunchTemplateByKind(''), undefined);
    assert.equal(mobiusLaunchTemplateByKind(undefined), undefined);
    assert.equal(mobiusLaunchTemplateByKind(null), undefined);
    assert.equal(mobiusLaunchTemplateByKind({ kind: 'file' }), undefined);
});

test('launch template choices create fresh configuration objects', () => {
    const first = mobiusLaunchTemplateChoices();
    const second = mobiusLaunchTemplateChoices();
    assert.notEqual(first[0], second[0]);
    assert.notEqual(first[0].configuration, second[0].configuration);
    assert.notEqual(first[0].configuration.sourceLanguages, second[0].configuration.sourceLanguages);
});
