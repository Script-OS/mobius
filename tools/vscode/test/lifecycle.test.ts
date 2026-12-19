import test from 'node:test';
import assert from 'node:assert/strict';
import {
    LanguageClientLifecycle,
    LifecyclePhase,
    ManagedClient
} from '../src/core/lifecycle';

class FakeClient implements ManagedClient {
    readonly events: string[] = [];
    startError?: Error;
    stopError?: Error;
    disposeError?: Error;

    async start(): Promise<void> {
        this.events.push('start');
        if (this.startError)
            throw this.startError;
    }

    async stop(): Promise<void> {
        this.events.push('stop');
        if (this.stopError)
            throw this.stopError;
    }

    async dispose(): Promise<void> {
        this.events.push('dispose');
        if (this.disposeError)
            throw this.disposeError;
    }
}

test('starts once and restarts by stopping and disposing the old client', async () => {
    const clients: FakeClient[] = [];
    const errors: Array<[LifecyclePhase, unknown]> = [];
    const lifecycle = new LanguageClientLifecycle(() => {
        const client = new FakeClient();
        clients.push(client);
        return client;
    }, (phase, error) => errors.push([phase, error]));

    await lifecycle.start();
    await lifecycle.start();
    assert.equal(clients.length, 1);
    assert.deepEqual(clients[0].events, ['start']);

    await lifecycle.restart();
    assert.equal(clients.length, 2);
    assert.deepEqual(clients[0].events, ['start', 'stop', 'dispose']);
    assert.deepEqual(clients[1].events, ['start']);

    await lifecycle.restart();
    assert.equal(clients.length, 3);
    assert.deepEqual(clients[1].events, ['start', 'stop', 'dispose']);
    assert.deepEqual(errors, []);
});

test('reports a failed start and allows a later retry', async () => {
    const clients: FakeClient[] = [];
    const errors: Array<[LifecyclePhase, unknown]> = [];
    const startError = new Error('server failed');
    const lifecycle = new LanguageClientLifecycle(() => {
        const client = new FakeClient();
        if (clients.length === 0)
            client.startError = startError;
        clients.push(client);
        return client;
    }, (phase, error) => errors.push([phase, error]));

    await lifecycle.start();
    assert.deepEqual(clients[0].events, ['start']);
    assert.deepEqual(errors, [['start', startError]]);

    await lifecycle.start();
    assert.equal(clients.length, 2);
    assert.deepEqual(clients[1].events, ['start']);
    assert.deepEqual(errors, [['start', startError]]);
});

test('still disposes when stopping fails and logs teardown errors', async () => {
    const clients: FakeClient[] = [];
    const errors: Array<[LifecyclePhase, unknown]> = [];
    const stopError = new Error('stop failed');
    const disposeError = new Error('dispose failed');
    const lifecycle = new LanguageClientLifecycle(() => {
        const client = new FakeClient();
        client.stopError = stopError;
        client.disposeError = disposeError;
        clients.push(client);
        return client;
    }, (phase, error) => errors.push([phase, error]));

    await lifecycle.start();
    await lifecycle.restart();

    assert.deepEqual(clients[0].events, ['start', 'stop', 'dispose']);
    assert.deepEqual(errors, [
        ['stop', stopError],
        ['dispose', disposeError]
    ]);
    assert.deepEqual(clients[1].events, ['start']);
});

test('reports factory errors and ignores start after disposal', async () => {
    const errors: Array<[LifecyclePhase, unknown]> = [];
    const createError = new Error('cannot create');
    const lifecycle = new LanguageClientLifecycle(() => {
        throw createError;
    }, (phase, error) => errors.push([phase, error]));

    await lifecycle.start();
    assert.deepEqual(errors, [['create', createError]]);

    const clients: FakeClient[] = [];
    const second = new LanguageClientLifecycle(() => {
        const client = new FakeClient();
        clients.push(client);
        return client;
    }, () => undefined);
    await second.start();
    await second.dispose();
    await second.start();
    assert.equal(clients.length, 1);
    assert.deepEqual(clients[0].events, ['start', 'stop', 'dispose']);
});
