export const COMPILER_PATH_SETTING = 'mobius.compilerPath';

export interface LanguageServerLaunchSpec {
    command: string;
    args: string[];
    cwd?: string;
}

export function createLanguageServerLaunchSpec(compilerPath: string,
    workspaceRoot?: string): LanguageServerLaunchSpec {
    if (workspaceRoot)
        return { command: compilerPath, args: ['ls'], cwd: workspaceRoot };
    return { command: compilerPath, args: ['ls'] };
}
