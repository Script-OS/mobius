export interface MobiusWorkspaceProbe {
    hasBiuFiles(folderKey: string): Promise<boolean>;
    hasPackageYaml(folderKey: string): Promise<boolean>;
}

export class MobiusWorkspaceAvailability {
    private readonly cache = new Map<string, Promise<boolean>>();

    constructor(private readonly probe: MobiusWorkspaceProbe) {}

    isMobiusWorkspace(folderKey: string): Promise<boolean> {
        const cached = this.cache.get(folderKey);
        if (cached !== undefined)
            return cached;
        const detection = this.detect(folderKey);
        this.cache.set(folderKey, detection);
        detection.catch(() => {
            if (this.cache.get(folderKey) === detection)
                this.cache.delete(folderKey);
        });
        return detection;
    }

    clear(): void {
        this.cache.clear();
    }

    private async detect(folderKey: string): Promise<boolean> {
        if (await this.probe.hasBiuFiles(folderKey))
            return true;
        return this.probe.hasPackageYaml(folderKey);
    }
}
