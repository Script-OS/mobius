export interface ManagedClient {
    start(): Promise<void>;
    stop(): Promise<void>;
    dispose(): Promise<void>;
}

export type LifecyclePhase = 'create' | 'start' | 'stop' | 'dispose';
export type LifecycleErrorHandler = (phase: LifecyclePhase, error: unknown) => void;

export class LanguageClientLifecycle {
    private client: ManagedClient | null = null;
    private operation: Promise<void> = Promise.resolve();
    private disposed = false;

    constructor(private readonly createClient: () => ManagedClient,
        private readonly onError: LifecycleErrorHandler) { }

    start(): Promise<void> {
        return this.enqueue(() => this.startInternal());
    }

    restart(): Promise<void> {
        return this.enqueue(async () => {
            if (this.disposed)
                return;
            await this.stopInternal();
            await this.startInternal();
        });
    }

    dispose(): Promise<void> {
        this.disposed = true;
        return this.enqueue(() => this.stopInternal());
    }

    private enqueue(operation: () => Promise<void>): Promise<void> {
        const next = this.operation.then(operation, operation);
        this.operation = next.catch(() => undefined);
        return next;
    }

    private async startInternal(): Promise<void> {
        if (this.disposed || this.client !== null)
            return;
        let client: ManagedClient;
        try {
            client = this.createClient();
        } catch (error) {
            this.onError('create', error);
            return;
        }
        this.client = client;
        try {
            await client.start();
        } catch (error) {
            this.client = null;
            this.onError('start', error);
        }
    }

    private async stopInternal(): Promise<void> {
        if (this.client === null)
            return;
        const client = this.client;
        this.client = null;
        try {
            await client.stop();
        } catch (error) {
            this.onError('stop', error);
        }
        try {
            await client.dispose();
        } catch (error) {
            this.onError('dispose', error);
        }
    }
}
