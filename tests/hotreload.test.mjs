import assert from 'node:assert/strict';
import test from 'node:test';
import { hotreload } from '../tools/hotreload.mjs';

const image = Buffer.alloc(512);
image.write('NSO0');
const host = '127.0.0.1';
const autostart = '/switch/sw2-webfile-manager/sw2-webfile-manager.nso';

function simulate(t, options = {}) {
    const events = [];
    let state = 'running';
    const ok = text => ({ status: 0, text });
    const loader = {
        listChildren: () => ok('count=2\npid=209\npid=212\n'),
        killProcess({ pid }) {
            events.push(`stop ${pid}`);
            state = 'stopped';
            return ok(`pid=${pid}\n`);
        },
        uploadNso({ image: sent }) {
            assert.deepEqual(sent, image);
            events.push('start');
            state = 'started';
            return ok('pid=213\n');
        },
    };
    t.mock.method(globalThis, 'fetch', async (url, init) => {
        const { pathname, searchParams } = new URL(url);
        const path = searchParams.get('path');
        if (pathname === '/api/health') {
            if (state === 'stopped') {
                throw new Error('offline', { cause: { code: options.stopError || 'ECONNREFUSED' } });
            }
            const oldPid = options.legacy ? undefined : 212;
            const pid = state === 'started' ? (options.newPid ?? 213) : oldPid;
            return Response.json({ status: 'ok', port: 7777, smProxy: true, sdOpen: true, uptimeMs: 456, pid });
        }
        if (pathname === '/api/upload') {
            assert.equal(init.method, 'POST');
            assert.equal(searchParams.get('overwrite'), '1');
            assert.equal(path, autostart);
            assert.deepEqual(init.body, image);
            events.push('upload');
            return Response.json({ path, size: image.length, replaced: true });
        }
        assert.equal(pathname, '/api/download');
        events.push(`verify ${path}`);
        return new Response(path === options.corrupt ? Buffer.alloc(image.length) : image);
    });
    return { events, run: pid => hotreload(host, pid, image, loader) };
}

test('verifies autostart before stopping only the manager, then verifies /main', async t => {
    const { run, events } = simulate(t);
    await run();
    assert.deepEqual(events, ['upload', `verify ${autostart}`, 'stop 212', 'start', 'verify /main']);
});

test('older builds require a confirmed live PID', async t => {
    const { run, events } = simulate(t, { legacy: true });
    await assert.rejects(run(), /No manager PID/);
    await assert.rejects(run(987), /not a live loader child/);
    assert.deepEqual(events, []);
    await run(212);
});

test('an explicit PID never overrides the one reported by the manager', async t => {
    const { run, events } = simulate(t);
    await assert.rejects(run(209), /PID mismatch/);
    assert.deepEqual(events, []);
});

test('a bad SD copy leaves the manager running', async t => {
    const { run, events } = simulate(t, { corrupt: autostart });
    await assert.rejects(run(), /SHA-256 mismatch/);
    assert.deepEqual(events, ['upload', `verify ${autostart}`]);
});

test('a timeout is not proof of shutdown', async t => {
    const { run, events } = simulate(t, { stopError: 'ETIMEDOUT' });
    await assert.rejects(run(), /offline/);
    assert.ok(!events.includes('start'));
});

test('refuses another instance on the same port', async t => {
    await assert.rejects(simulate(t, { newPid: 214 }).run(), /Expected PID 213/);
});

test('rejects a mismatched running image', async t => {
    await assert.rejects(simulate(t, { corrupt: '/main' }).run(), /SHA-256 mismatch for \/main/);
});
