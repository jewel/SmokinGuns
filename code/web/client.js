// Starts the game in the page and is its operating system: web_sys.c and
// web_net.c call the methods of Host. What to play comes from config.json,
// which is described in README.md.

import { Pak } from './pak.js';
import { Input } from './input.js';
import { Intro } from './intro.js';

const $ = id => document.getElementById(id);
const canvas = $('canvas');

class Host {
    constructor(config, intro) {
        this.config = config;
        this.intro = intro;
        this.packets = [];
        this.input = new Input(canvas, $('stage'), {
            onHint: show => { $('hint').hidden = !show; },
            onFullscreen: (on, allKeys) => {
                $('fullscreen').textContent = on ? 'Leave full screen' : 'Full screen';
                if (on) toast(allKeys ? 'Ctrl crouches in full screen. Hold Esc to leave it.' : 'Press Esc to leave full screen.');
            },
        });
        $('fullscreen').addEventListener('click', () => { $('fullscreen').blur(); this.input.toggleFullscreen(); });
    }

    // ---- frames

    async waitFrame() {
        if (this.intro) {
            // the engine has started, and stays quiet until its first frame
            await this.intro.over;
            this.intro = null;
        }
        await new Promise(resolve => {
            const done = () => {
                cancelAnimationFrame(frame);
                clearTimeout(timer);
                document.removeEventListener('visibilitychange', done);
                resolve();
            };
            // a hidden page gets no frames, but the server wants to hear from it
            const frame = document.hidden ? 0 : requestAnimationFrame(done);
            const timer = document.hidden ? setTimeout(done, 100) : 0;
            document.addEventListener('visibilitychange', done);
        });
    }

    // ---- game data

    async openPak() {
        this.pak = await Pak.open(new URL(this.config.pak, location.href).href, pak => this.showProgress(pak));
        this.files = await (await fetch(this.config.prefetch)).json().catch(() => ({ menu: [], common: [], bots: [], maps: {} }));
        this.pak.tidy().catch(e => console.warn('pak: storage:', e));
    }

    // local is whether the page runs the server itself, and with it the bots
    async loadingMap(map, local) {
        map = map.toLowerCase();
        const names = [...this.files.common, ...(this.files.maps[map] || [])];
        if (local) names.push(...this.files.bots, `maps/${map}.aas`, `maps/${map}.nav`, `maps/${map}.ai`);
        // what this misses is fetched when the engine asks for it
        await this.pak.prefetch(names).catch(e => console.error('pak:', e));
    }

    showProgress({ wanted, received }) {
        const from = this.progressFrom || 0;
        // not worth a word when it is only a file or two
        const busy = received < wanted && (wanted - from > 1e6 || !$('progress').hidden);
        if (!busy && !$('progress').hidden) status('');
        $('progress').hidden = !busy;
        if (received >= wanted) this.progressFrom = wanted;
        if (!busy) return;
        $('progress').value = (received - from) / (wanted - from);
        const mb = n => (n / 1e6).toFixed(0);
        status(`Fetching game files: ${mb(received - from)} of ${mb(wanted - from)} MB`);
    }

    // ---- the server, through the relay

    connect() {
        return new Promise(resolve => {
            let wait = 500;
            const open = () => {
                const ws = new WebSocket(new URL(this.config.relay, location.href.replace(/^http/, 'ws')));
                ws.binaryType = 'arraybuffer';
                ws.onmessage = ({ data }) => {
                    if (typeof data !== 'string') {
                        if (this.packets.length < 1000) this.packets.push(new Uint8Array(data));
                        return;
                    }
                    // the game server is up and will get what we send
                    const hello = JSON.parse(data);
                    this.ws = ws;
                    wait = 500;
                    this.showLine('');
                    if (this.session && this.session !== hello.session) this.module?._Web_ServerRestarted();
                    this.session = hello.session;
                    resolve(hello);
                };
                ws.onclose = () => {
                    this.ws = null;
                    if (this.ended) return;
                    setTimeout(open, wait);
                    wait = Math.min(wait * 1.6, 10000);
                };
            };
            open();
        });
    }

    sendPacket(bytes) {
        if (this.ws?.readyState !== WebSocket.OPEN) {
            // only now does it matter to whoever is in the menu or playing alone
            this.showLine(this.session ? 'Lost the server, reconnecting…' : 'Waiting for the server…');
            return;
        }
        // when the line is stuck, old packets are no use to anyone
        if (this.ws.bufferedAmount < 65536) this.ws.send(bytes);
    }

    showLine(text) {
        if (text === (this.line || '')) return;
        this.line = text;
        status(text);
    }

    receivePacket() { return this.packets.shift(); }

    // ---- the engine

    command(text) { this.module?.ccall('Web_Command', null, ['string'], [text]); }

    async start() {
        const { config } = this;
        // the server is up by the time somebody chooses Multiplayer
        const server = config.relay ? this.connect() : null;
        const map = config.relay ? null : config.map;
        await this.openPak();
        status('Loading…');
        if (map) this.loadingMap(map, true);    // no need to wait for the engine to ask
        else await this.pak.prefetch(this.files.menu).catch(e => console.error('pak:', e));

        const args = ['+set', 'fs_game', '', '+set', 'sv_pure', '0', '+set', 'r_mode', '-2'];
        const set = (name, value) => args.push('+set', name, value);
        if (config.name) set('name', config.name);
        set('ui_nameLocked', config.name ? '1' : '0');
        set('ui_webServer', config.relay ? 'server' : 'none');
        args.push(...(config.args || []));
        args.push(...(map ? ['+map', map] : []));

        const create = (await import(new URL(config.engine, location.href))).default;
        await create({
            canvas, arguments: args, host: this,
            preRun: [module => {
                this.module = module;
                restoreSettings(module);
            }],
            onRuntimeInitialized: () => {
                this.input.start(this.module);
                status('');
                if (!map) this.fetchAhead(server);
            },
            print: text => console.log(text),
            printErr: text => console.log(text),
            onExit: () => this.end('You left the game.'),
            onAbort: what => this.end(`The game crashed: ${what}`),
        });
    }

    // while they watch the intro or look at the menu, get what they are about
    // to need
    async fetchAhead(server) {
        await this.pak.prefetch(this.files.common).catch(e => console.error('pak:', e));
        if (server) await this.loadingMap((await server).map || '');
    }

    end(text) {
        if (this.ended) return;
        this.ended = true;
        this.ws?.close();
        if (document.pointerLockElement) document.exitPointerLock();
        if (document.fullscreenElement) document.exitFullscreen();
        status('');
        showMessage(text, 'Play again');
    }
}

// ---- settings: the engine writes a config file, kept in localStorage

const SETTINGS = '/home/web_user/.config/SmokinGuns/smokinguns/smokinguns2.cfg';

function restoreSettings({ FS }) {
    let saved = null;
    try {
        saved = localStorage.getItem('smokinguns2.cfg');
    } catch { /* no storage, no settings */ }
    if (saved && !saved.includes('seta web_bots ')) {
        // from before single player came with bots: when every slot is still
        // closed, web.cfg fills them
        const slots = /^seta ui_(red|blue)team\d .*\n/gm;
        if ((saved.match(slots) || []).every(l => l.endsWith('"0"\n'))) {
            saved = saved.replace(slots, '').replace(/^seta ui_(actualN|n)etGametype .*\n/gim, '');
        }
    }
    if (saved) {
        FS.mkdirTree(SETTINGS.replace(/\/[^/]*$/, ''));
        FS.writeFile(SETTINGS, saved);
    }
    const save = () => {
        try {
            const text = FS.readFile(SETTINGS, { encoding: 'utf8' });
            if (text && text !== saved) localStorage.setItem('smokinguns2.cfg', saved = text);
        } catch { /* not written yet */ }
    };
    setInterval(save, 2000);
    window.addEventListener('pagehide', save);
}

// ---- the page around it

function status(text) { $('status').textContent = text; }

let toastTimer;
function toast(text) {
    $('toast').textContent = text;
    $('toast').hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { $('toast').hidden = true; }, 5000);
}

function showMessage(text, button) {
    $('message-text').textContent = text;
    $('message-button').textContent = button || '';
    $('message-button').hidden = !button;
    $('message').hidden = false;
}

async function main() {
    $('message-button').addEventListener('click', () => location.reload());
    if (!('Suspending' in WebAssembly)) {
        showMessage('This needs a current version of Chrome or Edge (137 or later).');
        return;
    }
    try {
        new WebAssembly.Module(Uint8Array.of(0, 0x61, 0x73, 0x6d, 1, 0, 0, 0));
    } catch {
        showMessage("The site doesn't let this page run WebAssembly: its Content-Security-Policy needs 'wasm-unsafe-eval' in script-src.");
        return;
    }
    const response = await fetch('config.json', { cache: 'no-store' });
    if (!response.ok) throw new Error(`config.json: status ${response.status}`);
    const config = await response.json();
    if (config.title) document.title = $('title').textContent = config.title;
    $('player').textContent = config.name || '';

    // ahead of the game's own handlers for keys
    const host = new Host(config, new Intro(config.intro));
    window.game = host;
    // Ctrl+W is too close to walking while crouched
    window.addEventListener('beforeunload', e => { if (host.module && !host.ended) e.preventDefault(); });
    if (config.relay) stayAwake();
    await host.start();
}

// The host may stop servers that get no requests, and may not count what goes
// over a WebSocket. So while somebody is playing, make one now and then.
function stayAwake() {
    let active = false;
    for (const type of ['keydown', 'mousedown']) window.addEventListener(type, () => { active = true; }, { capture: true, passive: true });
    setInterval(() => {
        if (active) fetch('config.json', { cache: 'no-store' }).catch(() => {});
        active = false;
    }, 10 * 60 * 1000);
}

main().catch(e => {
    console.error(e);
    showMessage(`The game couldn't start: ${e.message}`, 'Try again');
});
