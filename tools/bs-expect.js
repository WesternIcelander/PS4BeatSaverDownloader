// Reference for the host test of src/beatsaver.c: prints the same line per map as tests/host/bs_parse_test.c,
// straight from the JSON with Node. Field sizes match src/beatsaver.h (strings cut on a UTF-8 boundary).
// Usage: node tools/bs-expect.js <map|page|ids> <file.json>...
'use strict';
const fs = require('fs');

function cut(s, cap) { // at most cap-1 bytes, not inside a character
    const b = Buffer.from(s == null ? '' : String(s), 'utf8');
    if (b.length < cap) return b.toString('utf8');
    let n = cap - 1;
    while (n && (b[n] & 0xc0) === 0x80) n--;
    return b.subarray(0, n).toString('utf8');
}
const str = (v, cap) => cut(typeof v === 'string' ? v : '', cap);
const num = (v) => (typeof v === 'number' ? v : typeof v === 'boolean' ? (v ? 1 : 0) : 0);
const int = (v) => Math.trunc(num(v));
const flag = (v) => (num(v) !== 0 ? 1 : 0);
const clean = (s) => s.replace(/[\t\n\r]/g, ' ');

function folderName(key, song, mapper) {
    const raw = `${key} (${song} - ${mapper})`;
    return cut(raw.replace(/["<>|:*?\\/\x00-\x1f]/g, ''), 1024);
}

function line(m) {
    if (!m || typeof m !== 'object') return null;
    const meta = m.metadata || {}, stats = m.stats || {};
    const versions = Array.isArray(m.versions) ? m.versions : [];
    const v = versions.find((x) => x && x.state === 'Published') || versions[0] || {};
    const key = str(m.id, 16), hash = str(v.hash, 41);
    if (!key || Buffer.byteLength(hash) !== 40) return null;
    const songName = str(meta.songName, 256), mapper = str(meta.levelAuthorName, 128);
    const f = [key, hash, str(m.name, 256), songName, str(meta.songSubName, 256), str(meta.songAuthorName, 256),
        mapper, str((m.uploader || {}).name, 64), str(m.uploaded, 32)].map(clean);
    f.push(num(meta.bpm).toFixed(3), int(meta.duration), int(stats.upvotes), int(stats.downvotes),
        num(stats.score).toFixed(4), flag(m.ranked), flag(m.automapper));
    f.push(...[v.downloadURL, v.coverURL, v.previewURL].map((u) => clean(str(u, 192))));
    const diffs = (Array.isArray(v.diffs) ? v.diffs : []).slice(0, 40);
    f.push(diffs.length);
    for (const d of diffs)
        f.push(`${str(d.characteristic, 24)}/${str(d.difficulty, 12)}/${num(d.nps).toFixed(3)}/${int(d.notes)}/` +
            `${flag(d.chroma)}${flag(d.ne)}${flag(d.me)}${flag(d.cinema)}`);
    f.push(clean(folderName(key, songName, mapper)));
    return f.join('\t');
}

function playlistLine(p) {
    if (!p || typeof p !== 'object') return null;
    const st = p.stats || {};
    const id = int(p.playlistId), dl = str(p.downloadURL, 192);
    if (id <= 0 || !dl) return null;
    return [id, str(p.name, 256), str((p.owner || {}).name, 64), str(p.description, 1024), str(p.playlistImage, 192), dl,
        int(st.totalMaps), int(st.mapperCount), int(st.totalDuration), int(st.upVotes), int(st.downVotes),
        num(st.avgScore).toFixed(4), typeof p.curatedAt === 'string' ? 1 : 0].map((x) => clean(String(x))).join('\t');
}

const hex40 = (s) => /^[0-9a-fA-F]{40}$/.test(s);
function songLine(s) {
    let hash = str(s.hash, 41);
    const levelid = str(s.levelid, 128);
    if (!hex40(hash)) hash = levelid.startsWith('custom_level_') && hex40(levelid.slice(13)) ? levelid.slice(13) : '';
    return [hash.toLowerCase(), str(s.key, 16).toLowerCase(), clean(str(s.songName, 96))].join('\t');
}

const [mode, ...files] = process.argv.slice(2);
for (const file of files) {
    const j = JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, ''));
    if (mode === 'playlists') {
        for (const p of (j.docs || []).slice(0, 20)) { const l = playlistLine(p); if (l !== null) console.log(l); }
        continue;
    }
    if (mode === 'bplist') {
        console.log('# ' + clean(str(j.playlistTitle, 128)) + '\t' + j.songs.length);
        for (const s of j.songs) console.log(songLine(s));
        continue;
    }
    const maps = mode === 'map' ? [j] : mode === 'page' ? (j.docs || []).slice(0, 20) : Object.values(j);
    for (const m of maps) {
        const l = line(m);
        if (l !== null) console.log(l);
    }
}
