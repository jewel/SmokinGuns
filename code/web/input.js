// Keyboard and mouse for the game, around what Chrome keeps to itself:
//
// - Ctrl+W, Ctrl+T and Ctrl+N can't be stopped in a window, and Ctrl is crouch
//   with W to walk. So in a window the game doesn't get Ctrl at all (C crouches
//   too), and the page asks before it closes. In full screen the keyboard lock
//   gives us every key.
// - Esc ends pointer lock in a window without a key press for us to see, so
//   losing the pointer counts as pressing Esc.
// - The pointer can only be locked by a click or a key other than Esc.

const NAMES = {
    Tab: 'TAB', Enter: 'ENTER', Escape: 'ESCAPE', Space: 'SPACE', Backspace: 'BACKSPACE',
    CapsLock: 'CAPSLOCK', Pause: 'PAUSE', ScrollLock: 'SCROLLOCK',
    ArrowUp: 'UPARROW', ArrowDown: 'DOWNARROW', ArrowLeft: 'LEFTARROW', ArrowRight: 'RIGHTARROW',
    AltLeft: 'ALT', AltRight: 'ALT', ControlLeft: 'CTRL', ControlRight: 'CTRL', ShiftLeft: 'SHIFT', ShiftRight: 'SHIFT',
    Insert: 'INS', Delete: 'DEL', PageDown: 'PGDN', PageUp: 'PGUP', Home: 'HOME', End: 'END',
    Numpad7: 'KP_HOME', Numpad8: 'KP_UPARROW', Numpad9: 'KP_PGUP', Numpad4: 'KP_LEFTARROW', Numpad5: 'KP_5',
    Numpad6: 'KP_RIGHTARROW', Numpad1: 'KP_END', Numpad2: 'KP_DOWNARROW', Numpad3: 'KP_PGDN', NumpadEnter: 'KP_ENTER',
    Numpad0: 'KP_INS', NumpadDecimal: 'KP_DEL', NumpadDivide: 'KP_SLASH', NumpadSubtract: 'KP_MINUS',
    NumpadAdd: 'KP_PLUS', NumLock: 'KP_NUMLOCK', NumpadMultiply: 'KP_STAR', NumpadEqual: 'KP_EQUALS',
};
// where the keyboard's layout isn't known, take it for a US one
const US = {
    Minus: '-', Equal: '=', BracketLeft: '[', BracketRight: ']', Backslash: '\\', Semicolon: ';',
    Quote: "'", Backquote: '`', Comma: ',', Period: '.', Slash: '/',
};
const BUTTONS = ['MOUSE1', 'MOUSE3', 'MOUSE2', 'MOUSE4', 'MOUSE5'];

const NONE = 0, POINT = 1, LOOK = 2;    // mouseMode_t in web_input.c

export class Input {
    constructor(canvas, stage, { onHint, onFullscreen }) {
        Object.assign(this, { canvas, stage, onHint, onFullscreen });
        this.mode = NONE;
        this.wheel = 0;
        this.keyboardLocked = false;
        this.down = new Map();      // code -> key number it went down as
    }

    // from here on the game gets the events
    start(module) {
        this.module = module;
        const number = name => module.ccall('Web_KeyNumber', 'number', ['string'], [name]);
        this.numbers = new Map(Object.entries(NAMES).map(([code, name]) => [code, number(name)]));
        for (let i = 1; i <= 15; i++) this.numbers.set(`F${i}`, number(`F${i}`));
        this.buttons = BUTTONS.map(number);
        [this.escape, this.console, this.wheelUp, this.wheelDown] = ['ESCAPE', 'CONSOLE', 'MWHEELUP', 'MWHEELDOWN'].map(number);
        navigator.keyboard?.getLayoutMap?.().then(m => { this.layout = m; }).catch(() => {});

        // ahead of SDL's own handlers, which are on the same elements
        const on = (target, type, handler) => target.addEventListener(type, e => {
            if (handler.call(this, e) !== false) e.stopImmediatePropagation();
        }, { capture: true, passive: false });
        on(window, 'keydown', this.keyDown);
        on(window, 'keyup', this.keyUp);
        on(window, 'keypress', () => {});
        on(window, 'paste', this.paste);
        on(this.canvas, 'mousedown', this.mouseDown);
        on(window, 'mouseup', this.mouseUp);
        on(window, 'mousemove', this.mouseMove);
        on(this.canvas, 'wheel', this.mouseWheel);
        on(this.canvas, 'contextmenu', e => e.preventDefault());
        for (const type of ['mouseenter', 'mouseleave', 'touchstart', 'touchmove', 'touchend', 'touchcancel']) on(this.canvas, type, () => {});
        on(document, 'pointerlockchange', this.lockChanged);
        window.addEventListener('blur', () => this.release());
        document.addEventListener('fullscreenchange', () => this.fullscreenChanged());
    }

    key(number, down) {
        if (number > 0) this.module._Web_Key(number, down ? 1 : 0);
    }

    release() {
        this.down.clear();
        this.module._Web_ReleaseKeys();
    }

    get locked() { return document.pointerLockElement === this.canvas; }

    // ---- keyboard

    keyNumber(e) {
        const named = this.numbers.get(e.code);
        if (named) return named;
        const char = this.layout?.get(e.code) ?? US[e.code] ?? /^(?:Key|Digit)(.)$/.exec(e.code)?.[1];
        if (char === '`' || char === '~') return this.console;
        const code = char?.length === 1 ? char.toLowerCase().charCodeAt(0) : 0;
        return code > 32 && code < 127 ? code : 0;
    }

    // a control on the page has the keyboard
    elsewhere() {
        return document.activeElement && document.activeElement !== document.body && document.activeElement !== this.canvas;
    }

    keyDown(e) {
        if (this.elsewhere()) return false;
        if (e.code === 'F12' || (e.ctrlKey && e.shiftKey && 'IJC'.includes(e.key))) return false;   // developer tools
        if ((e.ctrlKey || e.metaKey) && e.code === 'KeyV' && this.mode !== LOOK) return;            // becomes a paste
        e.preventDefault();
        if (e.code === 'F11') {
            if (!e.repeat) this.toggleFullscreen();
            return;
        }
        if (e.metaKey) return;      // these may never be reported going up
        const isCtrl = e.code === 'ControlLeft' || e.code === 'ControlRight';
        if (isCtrl && !this.keyboardLocked) return;
        if (this.mode === LOOK && !this.locked && e.code !== 'Escape') this.lock();

        const number = this.keyNumber(e);
        if (e.repeat && this.mode === LOOK) return;
        this.down.set(e.code, number);
        this.key(number, true);

        if (number === this.console) return;
        if (e.code === 'Backspace') this.module._Web_Char(8);
        else if (e.ctrlKey && !e.altKey && this.keyboardLocked && /^[a-z]$/i.test(e.key)) this.module._Web_Char(e.key.toLowerCase().charCodeAt(0) - 96);
        else if (e.key.length === 1 && (!e.ctrlKey || e.altKey)) this.module._Web_Char(e.key.codePointAt(0));
    }

    keyUp(e) {
        const number = this.down.get(e.code);
        if (number === undefined) return this.elsewhere() ? false : undefined;
        this.down.delete(e.code);
        this.key(number, false);
    }

    paste(e) {
        if (this.elsewhere()) return false;
        for (const c of (e.clipboardData?.getData('text') || '').split(/[\r\n]/)[0].slice(0, 200)) this.module._Web_Char(c.codePointAt(0));
        e.preventDefault();
    }

    // ---- mouse

    // called every frame
    setMouseMode(mode) {
        if (mode === this.mode) return;
        this.mode = mode;
        this.canvas.style.cursor = mode === NONE ? 'default' : 'none';
        if (mode === LOOK) {
            this.lock();
        } else {
            clearTimeout(this.retry);
            this.onHint(false);
            if (this.locked) {
                this.unlocking = true;
                document.exitPointerLock();
            }
        }
    }

    async lock(tries = 8) {
        clearTimeout(this.retry);
        if (this.locked || this.mode !== LOOK) return;
        try {
            // raw mouse movement, as in the other builds, where it can be had
            await this.canvas.requestPointerLock({ unadjustedMovement: true });
        } catch (e) {
            if (e.name === 'NotSupportedError') {
                try { await this.canvas.requestPointerLock(); } catch { /* below */ }
            }
        }
        if (this.locked || this.mode !== LOOK) return;
        this.onHint(true);
        // Chrome refuses for a second or so after Esc
        if (tries > 0) this.retry = setTimeout(() => this.lock(tries - 1), 250);
    }

    lockChanged() {
        if (this.locked) {
            this.onHint(false);
            clearTimeout(this.retry);
            if (this.mode !== LOOK) document.exitPointerLock();
        } else if (this.unlocking) {
            this.unlocking = false;
        } else if (this.mode === LOOK) {
            this.release();
            if (document.hasFocus()) {
                this.key(this.escape, true);
                this.key(this.escape, false);
            } else {
                this.onHint(true);
            }
        }
    }

    mouseDown(e) {
        e.preventDefault();
        document.activeElement?.blur?.();
        if (this.mode === LOOK && !this.locked) {
            this.lock();
            return;
        }
        this.point(e);
        this.key(this.buttons[e.button], true);
    }

    mouseUp(e) {
        if (e.target !== this.canvas && !this.locked) return false;
        e.preventDefault();         // the side buttons go back a page
        this.key(this.buttons[e.button], false);
    }

    mouseMove(e) {
        if (this.mode === LOOK) {
            if (this.locked) this.module._Web_MouseMove(e.movementX, e.movementY);
        } else {
            this.point(e);
        }
    }

    point(e) {
        const r = this.canvas.getBoundingClientRect();
        this.module._Web_MousePoint((e.clientX - r.left) / r.width, (e.clientY - r.top) / r.height);
    }

    mouseWheel(e) {
        e.preventDefault();
        if (this.mode === LOOK && !this.locked) return;
        // one step for each click of a wheel, and touchpads add up to one
        if (this.wheel * e.deltaY < 0) this.wheel = 0;
        this.wheel += e.deltaMode ? e.deltaY * 50 : e.deltaY;
        if (Math.abs(this.wheel) < 50) return;
        const number = this.wheel > 0 ? this.wheelDown : this.wheelUp;
        this.wheel = 0;
        this.key(number, true);
        this.key(number, false);
    }

    // ---- full screen

    async toggleFullscreen() {
        if (document.fullscreenElement) {
            await document.exitFullscreen();
            return;
        }
        await this.stage.requestFullscreen({ navigationUI: 'hide' });
        try {
            await navigator.keyboard.lock();
            this.keyboardLocked = !!document.fullscreenElement;
        } catch { /* only on https; Esc then leaves full screen */ }
        this.onFullscreen(true, this.keyboardLocked);
    }

    fullscreenChanged() {
        if (document.fullscreenElement) return;
        navigator.keyboard?.unlock?.();
        this.keyboardLocked = false;
        this.release();
        this.onFullscreen(false, false);
    }
}
