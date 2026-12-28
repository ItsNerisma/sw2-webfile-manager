import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { isIPv4 } from 'node:net';
import { homedir } from 'node:os';
import { resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';

const usage = 'Usage: npm run hotreload -- <console-ip> [--pid <confirmed-manager-pid>]';
const autostart = '/switch/sw2-webfile-manager/sw2-webfile-manager.nso';
const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');

function validPid(pid) {
    return Number.isInteger(pid) && pid > 0 && pid <= 0xffffffff;
}

async function loadClient() {
    const dir = process.env.CNL_DIR || resolve(homedir(), 'dev/CivSwitchNativeLoader');
    const tool = name => import(pathToFileURL(resolve(dir, 'tools', name + '.mjs')));
    const { listChildren } = await tool('children');
    const { killProcess } = await tool('kill');
    const { uploadNso } = await tool('send-nso');
    if (![listChildren, killProcess, uploadNso].every(fn => typeof fn === 'function')) {
        throw new Error(`Incompatible loader tools in ${dir}. Check CNL_DIR.`);
    }
    return { listChildren, killProcess, uploadNso };
}

export async function hotreload(host, confirmedPid, image, loader) {
    if (image.length < 0x100 || image.toString('latin1', 0, 4) !== 'NSO0') {
        throw new Error('Invalid build/homebrew.nso');
    }
    const base = `http://${host}:7777`;
    const target = { host, port: 6767 };
    const digest = sha256(image);
    console.log(`${base} · ${image.length} bytes · SHA-256 ${digest}`);

    async function request(path, options) {
        const response = await fetch(base + path, {
            ...options, redirect: 'error', signal: AbortSignal.timeout(15000),
        });
        if (!response.ok) throw new Error(`${path}: HTTP ${response.status} ${await response.text()}`);
        return response;
    }

    async function verify(path) {
        const response = await request('/api/download?path=' + encodeURIComponent(path));
        if (sha256(Buffer.from(await response.arrayBuffer())) !== digest) {
            throw new Error(`SHA-256 mismatch for ${path}`);
        }
        console.log(`Verified ${path}`);
    }

    async function health() {
        const info = await (await request('/api/health')).json();
        if (info.status !== 'ok' || info.port !== 7777 || info.smProxy !== true ||
            info.sdOpen !== true || !Number.isSafeInteger(info.uptimeMs)) {
            throw new Error('Manager is not ready on port 7777. Check /api/health.');
        }
        return info;
    }

    async function command(name, args = {}) {
        const reply = await loader[name]({ ...target, ...args });
        if (reply.status !== 0) throw new Error(`${name} failed: ${reply.text.trim()}`);
        return reply.text.trim();
    }

    async function checkManager() {
        const info = await health();
        // Older builds omit pid. Never infer it from child order or a previous boot.
        const pid = info.pid === undefined ? confirmedPid : info.pid;
        if (!validPid(pid)) {
            throw new Error('No manager PID. For older builds, verify it in the loader trace and pass --pid <pid>.');
        }
        if (confirmedPid !== undefined && confirmedPid !== pid) throw new Error('Manager PID mismatch');
        const children = await command('listChildren');
        if (!children.split('\n').includes(`pid=${pid}`)) throw new Error(`PID ${pid} is not a live loader child`);
        return { pid, uptimeMs: info.uptimeMs };
    }

    const old = await checkManager();
    console.log(`Updating ${autostart} (running PID ${old.pid})`);
    const upload = await request(`/api/upload?path=${encodeURIComponent(autostart)}&overwrite=1`, {
        method: 'POST', headers: { 'Content-Type': 'application/octet-stream' }, body: image,
    });
    const saved = await upload.json();
    if (saved.path !== autostart || saved.size !== image.length) throw new Error('Unexpected upload response');
    await verify(autostart);

    const current = await checkManager();
    if (current.pid !== old.pid || current.uptimeMs < old.uptimeMs) throw new Error('Manager changed during upload');
    const killed = await command('killProcess', { pid: old.pid });
    if (killed !== `pid=${old.pid}`) throw new Error(`Unexpected stop response: ${killed}`);

    // A timeout or HTTP error is not proof that the old listener released port 7777.
    await waitForPort(false);
    const started = await command('uploadNso', { image });
    const pid = Number(/^pid=(\d+)$/.exec(started)?.[1]);
    if (!validPid(pid) || pid === old.pid) throw new Error(`Unexpected launch response: ${started}`);
    console.log(`Started PID ${pid}`);
    const next = await waitForPort(true);
    if (next.pid !== pid) throw new Error(`Expected PID ${pid} on port 7777, got ${next.pid}`);
    await verify('/main');
    console.log(`Ready: ${base}`);

    async function waitForPort(open) {
        for (let attempt = 0; attempt < 30; attempt++) {
            try {
                const info = await health();
                if (open) return info;
            } catch (error) {
                if (error.cause?.code !== 'ECONNREFUSED') throw error;
                if (!open) return;
            }
            await sleep(300);
        }
        throw new Error(`Port 7777 did not ${open ? 'open' : 'close'}`);
    }
}

async function main(args) {
    if (args.length === 1 && args[0] === '--help') return console.log(usage);
    const [host, flag, value] = args;
    if (!isIPv4(host)) throw new Error(usage);
    let pid;
    if (args.length !== 1) {
        pid = Number(value);
        if (args.length !== 3 || flag !== '--pid' || !/^\d+$/.test(value) || !validPid(pid)) {
            throw new Error(usage);
        }
    }
    const loader = await loadClient();
    execFileSync('make', ['-s', '-B', 'check', 'test', 'legacy'], { stdio: 'inherit' });
    // Keep the same bytes through verification and restart, even if another build runs.
    const image = await readFile('build/homebrew.nso');
    await hotreload(host, pid, image, loader);
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
    main(process.argv.slice(2)).catch(error => {
        console.error('Hot reload failed:', error.message, error.cause?.message || '');
        process.exitCode = 1;
    });
}
