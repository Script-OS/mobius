import * as fs from 'node:fs';
import * as path from 'node:path';

export interface ResolveExecutableOptions {
    cwd?: string;
    envPath?: string;
    platform?: NodeJS.Platform;
    pathext?: string;
}

export async function resolveExecutable(command: string,
    options: ResolveExecutableOptions = {}): Promise<string | undefined> {
    const value = command.trim();
    if (value.length === 0)
        return undefined;
    const platform = options.platform ?? process.platform;
    if (path.isAbsolute(value) || value.includes('/') || value.includes('\\')) {
        const candidate = path.isAbsolute(value) ? value : path.resolve(options.cwd ?? process.cwd(), value);
        return await isExecutableFile(candidate, platform) ? candidate : undefined;
    }
    const envPath = options.envPath ?? process.env.PATH ?? '';
    const names = executableNames(value, platform, options.pathext ?? process.env.PATHEXT);
    for (const directory of envPath.split(path.delimiter)) {
        if (directory.length === 0)
            continue;
        for (const name of names) {
            const candidate = path.join(directory, name);
            if (await isExecutableFile(candidate, platform))
                return candidate;
        }
    }
    return undefined;
}

function executableNames(command: string, platform: NodeJS.Platform,
    pathext: string | undefined): string[] {
    if (platform !== 'win32' || path.extname(command).length > 0)
        return [command];
    const extensions = (pathext ?? '.COM;.EXE;.BAT;.CMD')
        .split(';')
        .map((extension) => extension.trim())
        .filter((extension) => extension.length > 0);
    return extensions.length > 0 ? extensions.map((extension) => command + extension) : [command];
}

async function isExecutableFile(filePath: string, platform: NodeJS.Platform): Promise<boolean> {
    try {
        const stats = await fs.promises.stat(filePath);
        if (!stats.isFile())
            return false;
        await fs.promises.access(filePath, platform === 'win32' ? fs.constants.F_OK : fs.constants.X_OK);
        return true;
    } catch {
        return false;
    }
}
