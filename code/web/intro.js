// The game's intro, for people to watch while it loads. It waits for a click on
// its play button, as Chrome allows no sound before one, and the downloads have
// a head start by then. It can be skipped at any time.

const $ = id => document.getElementById(id);

export class Intro {
    constructor(url) {
        this.over = new Promise(resolve => { this.resolve = resolve; });
        if (!url) {
            this.resolve();
            return;
        }

        const video = $('intro-video');
        const finish = () => {
            if (this.finished) return;
            this.finished = true;
            window.removeEventListener('keydown', key, true);
            video.pause();
            video.removeAttribute('src');
            video.load();       // lets go of the download
            $('intro').hidden = true;
            this.resolve();
        };
        const play = () => {
            $('intro-play').hidden = true;
            video.play().catch(finish);
        };
        const key = e => {
            if (document.activeElement === $('fullscreen')) return;
            const start = e.code === 'Enter' || e.code === 'Space';
            if (!start && e.code !== 'Escape') return;
            e.preventDefault();
            e.stopImmediatePropagation();
            if (e.repeat) return;
            if (start && !$('intro-play').hidden) play(); else finish();
        };
        window.addEventListener('keydown', key, true);
        $('intro-play').addEventListener('click', play);
        $('intro-skip').addEventListener('click', finish);
        video.addEventListener('ended', finish);
        video.addEventListener('error', finish);

        $('intro').hidden = false;
        video.preload = 'auto';
        video.src = url;
    }
}
