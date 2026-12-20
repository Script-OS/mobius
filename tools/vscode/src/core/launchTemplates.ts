import { type DebugConfigurationLike, MOBIUS_LANGUAGE_ID } from './debug';

export const MOBIUS_DEBUG_FILE_TEMPLATE_NAME = 'Mobius: Debug File';
export const MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME = 'Mobius: Debug Package';

export type MobiusLaunchTemplateKind = 'file' | 'package';

export interface MobiusLaunchTemplateChoice {
    kind: MobiusLaunchTemplateKind;
    label: string;
    description: string;
    configuration: DebugConfigurationLike;
}

export function mobiusLaunchTemplateChoices(): MobiusLaunchTemplateChoice[] {
    return [
        {
            kind: 'file',
            label: MOBIUS_DEBUG_FILE_TEMPLATE_NAME,
            description: '构建并调试当前活动的 .biu 文件（program: ${file}）',
            configuration: createLaunchTemplateConfiguration(
                MOBIUS_DEBUG_FILE_TEMPLATE_NAME,
                '${file}'
            )
        },
        {
            kind: 'package',
            label: MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME,
            description: '构建并调试当前工作区根目录的目录 module（program: ${workspaceFolder}，需要同名 .biu）',
            configuration: createLaunchTemplateConfiguration(
                MOBIUS_DEBUG_PACKAGE_TEMPLATE_NAME,
                '${workspaceFolder}'
            )
        }
    ];
}

export function mobiusLaunchTemplateByKind(
    kind: unknown
): MobiusLaunchTemplateChoice | undefined {
    if (kind !== 'file' && kind !== 'package')
        return undefined;
    return mobiusLaunchTemplateChoices().find((choice) => choice.kind === kind);
}

function createLaunchTemplateConfiguration(name: string,
    program: string): DebugConfigurationLike {
    return {
        name,
        type: 'lldb',
        request: 'launch',
        program,
        cwd: '${workspaceFolder}',
        sourceLanguages: [MOBIUS_LANGUAGE_ID]
    };
}
