// The game data is one big .pk3 (zip) file, of which any one map needs a small
// part. The engine reads it as if it were all there; this fetches the parts it
// reads with range requests, whole files at a time, and keeps them in IndexedDB
// for the next visit. Files are kept by their contents, so an updated pak only
// costs what changed in it.

const TAIL = 1 << 19;           // enough to hold the list of files at the end
const GAP = 1 << 15;            // rather fetch this much too much than ask again
const CHUNK = 2 << 20;          // how much to ask for in one request
const PARALLEL = 6;
const MEMORY = 128 << 20;       // how much to keep at hand

export class Pak {
    static async open(url, onProgress) {
        const pak = new Pak();
        pak.url = url;
        pak.onProgress = onProgress;
        pak.memory = new Map();     // entry -> bytes, least recently used first
        pak.memorySize = 0;
        pak.fetching = new Map();   // entry -> promise
        pak.wanted = pak.received = 0;
        pak.used = new Set();       // names the engine has read, to check the prefetch list with
        await pak.readDirectory();
        pak.db = await openDB().catch(e => (console.warn('no storage for game data:', e), null));
        return pak;
    }

    async readDirectory() {
        const r = await fetch(this.url, { headers: { Range: `bytes=-${TAIL}` } });
        const size = /\/(\d+)$/.exec(r.headers.get('Content-Range') || '');
        if (r.status !== 206 || !size) throw new Error(`can't read parts of ${this.url} (status ${r.status})`);
        this.size = +size[1];
        this.tail = new Uint8Array(await r.arrayBuffer());
        this.tailStart = this.size - this.tail.length;

        const view = new DataView(this.tail.buffer);
        let end = this.tail.length - 22;
        while (end >= 0 && view.getUint32(end, true) !== 0x06054b50) end--;
        if (end < 0) throw new Error(`${this.url} is not a pak`);
        const count = view.getUint16(end + 10, true);
        const start = view.getUint32(end + 16, true);
        if (start < this.tailStart) {
            this.tail = await this.fetchRange(start, this.size);
            this.tailStart = start;
        }

        const dir = new DataView(this.tail.buffer, this.tail.byteOffset);
        const text = new TextDecoder('latin1');
        this.entries = [];
        this.byName = new Map();
        for (let i = 0, p = start - this.tailStart; i < count; i++) {
            const nameLength = dir.getUint16(p + 28, true);
            const name = text.decode(this.tail.subarray(p + 46, p + 46 + nameLength)).toLowerCase();
            const entry = {
                name,
                start: dir.getUint32(p + 42, true),
                key: `${dir.getUint32(p + 16, true).toString(16)}-${dir.getUint32(p + 20, true)}-${name}`,
            };
            this.entries.push(entry);
            this.byName.set(name, entry);
            p += 46 + nameLength + dir.getUint16(p + 30, true) + dir.getUint16(p + 32, true);
        }
        this.entries.sort((a, b) => a.start - b.start);
        this.entries.forEach((e, i) => { e.end = this.entries[i + 1]?.start ?? start; });
        this.dataEnd = start;
    }

    entryAt(pos) {
        let low = 0, high = this.entries.length - 1;
        while (low < high) {
            const mid = (low + high + 1) >> 1;
            if (this.entries[mid].start <= pos) low = mid; else high = mid - 1;
        }
        return this.entries[low];
    }

    // copies bytes into the engine's memory if they are at hand
    read(heap, to, pos, length) {
        while (length > 0) {
            let bytes, start;
            if (pos >= this.tailStart) {
                [bytes, start] = [this.tail, this.tailStart];
            } else {
                const entry = this.entryAt(pos);
                bytes = this.memory.get(entry);
                if (!bytes) return false;
                this.memory.delete(entry);
                this.memory.set(entry, bytes);
                start = entry.start;
                this.used.add(entry.name);
            }
            const n = Math.min(length, start + bytes.length - pos);
            heap.set(bytes.subarray(pos - start, pos - start + n), to);
            [to, pos, length] = [to + n, pos + n, length - n];
        }
        return true;
    }

    // gets the files with these bytes, for when read couldn't
    async load(pos, length) {
        const entries = [];
        for (let p = pos; p < Math.min(pos + length, this.dataEnd);) {
            const entry = this.entryAt(p);
            entries.push(entry);
            p = entry.end;
        }
        console.debug('pak: fetching', entries.map(e => e.name).join(' '));
        try {
            await this.fetchEntries(entries);
            return 1;
        } catch (e) {
            console.error('pak:', e);
            return 0;
        }
    }

    prefetch(names) {
        return this.fetchEntries(names.map(n => this.byName.get(n)).filter(Boolean));
    }

    async fetchEntries(entries) {
        const waiting = new Set(), missing = [];
        for (const e of new Set(entries)) {
            if (this.memory.has(e)) continue;
            if (this.fetching.has(e)) waiting.add(this.fetching.get(e)); else missing.push(e);
        }
        if (missing.length) {
            const promise = this.fetchMissing(missing);
            missing.forEach(e => this.fetching.set(e, promise));
            waiting.add(promise);
            promise.catch(() => {}).finally(() => missing.forEach(e => this.fetching.delete(e)));
        }
        await Promise.all(waiting);
    }

    async fetchMissing(entries) {
        const stored = await this.fromStorage(entries);
        const ranges = [];
        for (const e of entries.filter((e, i) => !stored[i]).sort((a, b) => a.start - b.start)) {
            const last = ranges.at(-1);
            if (last && e.start - last.end <= GAP && e.end - last.start <= CHUNK) {
                last.entries.push(e);
                last.end = e.end;
            } else {
                ranges.push({ start: e.start, end: e.end, entries: [e] });
            }
        }
        if (!ranges.length) return;

        this.wanted += ranges.reduce((n, r) => n + r.end - r.start, 0);
        this.onProgress(this);
        const worker = async () => {
            for (let r; (r = ranges.shift());) {
                const bytes = await this.fetchRange(r.start, r.end);
                const parts = r.entries.map(e => [e, bytes.slice(e.start - r.start, e.end - r.start)]);
                parts.forEach(([e, b]) => this.remember(e, b));
                this.store(parts);
                this.received += r.end - r.start;
                this.onProgress(this);
            }
        };
        await Promise.all(Array.from({ length: PARALLEL }, worker));
    }

    async fetchRange(start, end) {
        for (let attempt = 0; ; attempt++) {
            try {
                const r = await fetch(this.url, { headers: { Range: `bytes=${start}-${end - 1}` } });
                if (r.status !== 206) throw new Error(`status ${r.status}`);
                const bytes = new Uint8Array(await r.arrayBuffer());
                if (bytes.length !== end - start) throw new Error('cut short');
                return bytes;
            } catch (e) {
                if (attempt >= 8) throw e;
                await new Promise(done => setTimeout(done, Math.min(250 * 2 ** attempt, 10000)));
            }
        }
    }

    remember(entry, bytes) {
        this.memory.set(entry, bytes);
        this.memorySize += bytes.length;
        for (const [old, b] of this.memory) {
            if (this.memorySize <= MEMORY || old === entry) break;
            this.memory.delete(old);
            this.memorySize -= b.length;
        }
    }

    // which of the entries were in storage; those are at hand afterwards
    async fromStorage(entries) {
        if (!this.db) return [];
        try {
            const files = this.db.transaction('files').objectStore('files');
            return await Promise.all(entries.map(async e => {
                const bytes = await result(files.get(e.key));
                if (bytes) this.remember(e, bytes);
                return !!bytes;
            }));
        } catch (e) {
            console.warn('pak: storage:', e);
            return [];
        }
    }

    store(parts) {
        if (!this.db) return;
        try {
            const files = this.db.transaction('files', 'readwrite').objectStore('files');
            files.transaction.onabort = () => console.warn('pak: storage:', files.transaction.error);
            parts.forEach(([e, bytes]) => files.put(bytes, e.key));
        } catch (e) {
            console.warn('pak: storage:', e);
        }
    }

    // drops stored files that this version of the game doesn't have
    async tidy() {
        if (!this.db) return;
        const current = new Set(this.entries.map(e => e.key));
        const files = this.db.transaction('files', 'readwrite').objectStore('files');
        for (const key of await result(files.getAllKeys())) if (!current.has(key)) files.delete(key);
    }
}

function result(request) {
    return new Promise((resolve, reject) => {
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
    });
}

function openDB() {
    const request = indexedDB.open('smokinguns', 1);
    request.onupgradeneeded = () => request.result.createObjectStore('files');
    return result(request);
}
