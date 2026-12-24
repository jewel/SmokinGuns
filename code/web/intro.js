// The game's intro, for people to watch while it loads. They see it once: it
// goes on when the game is ready before it, and can be skipped at any time.

const $ = id => document.getElementById(id);
const KEYS = ['Escape', 'Enter', 'Space'];

export class Intro {
    constructor(url) {
        this.over = new Promise(resolve => { this.resolve = resolve; });
        let seen = false;
        try { seen = !!localStorage.getItem('introSeen'); } catch { /* no storage, then every time */ }
        if (!url || seen) {
            this.resolve();
            return;
        }

        const video = $('intro-video');
        const finish = () => {
            if (this.finished) return;
            this.finished = true;
            try { localStorage.setItem('introSeen', '1'); } catch { /* as above */ }
            window.removeEventListener('keydown', key, true);
            video.pause();
            video.removeAttribute('src');
            video.load();       // lets go of the download
            $('intro').hidden = true;
            this.resolve();
        };
        const key = e => {
            if (!KEYS.includes(e.code) || document.activeElement === $('fullscreen')) return;
            e.preventDefault();
            e.stopImmediatePropagation();
            finish();
        };
        window.addEventListener('keydown', key, true);
        $('intro-skip').addEventListener('click', finish);
        video.addEventListener('ended', finish);
        video.addEventListener('error', finish);
        $('intro').addEventListener('click', () => {
            video.muted = false;
            $('intro-sound').hidden = true;
            video.play().catch(() => {});
        });

        $('intro').hidden = false;
        video.src = url;
        video.play().catch(e => {
            if (e.name !== 'NotAllowedError') return;
            // no sound before the first click, unless Chrome knows the site
            video.muted = true;
            $('intro-sound').hidden = false;
            return video.play();
        }).catch(finish);
    }

    // the game could start now
    ready() { $('intro-skip').textContent = 'Play'; }
}
