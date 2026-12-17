// Writes hand-made zips that test src/unzip.c's edge cases, plus expect.tsv (zip name, expected outcome).
// Expected outcome: "ok <files> <skipped>" or "err <text the error must contain>".
// Usage: node tools/make-test-zips.js <out dir>
'use strict';
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const CRC_TABLE = Array.from({ length: 256 }, (_, n) => {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    return c >>> 0;
});
function crc32(buf) {
    let c = 0xffffffff;
    for (const b of buf) c = CRC_TABLE[(c ^ b) & 0xff] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
}

// entries: {name, data, method=8, flags=0, crc?, usize?, csize?, raw? (compressed bytes override)}
function zip(entries, opts = {}) {
    const locals = [], centrals = [];
    let offset = 0;
    for (const e of entries) {
        const name = Buffer.from(e.name, 'utf8');
        const data = Buffer.from(e.data || '');
        const method = e.method ?? 8;
        const comp = e.raw ?? (method === 8 ? zlib.deflateRawSync(data) : data);
        const crc = e.crc ?? crc32(data);
        const usize = e.usize ?? data.length, csize = e.csize ?? comp.length;
        const flags = e.flags ?? 0x800;
        const lh = Buffer.alloc(30);
        lh.writeUInt32LE(0x04034b50, 0); lh.writeUInt16LE(20, 4); lh.writeUInt16LE(flags, 6);
        lh.writeUInt16LE(method, 8); lh.writeUInt32LE(crc, 14); lh.writeUInt32LE(csize >>> 0, 18);
        lh.writeUInt32LE(usize >>> 0, 22); lh.writeUInt16LE(name.length, 26);
        const ch = Buffer.alloc(46);
        ch.writeUInt32LE(0x02014b50, 0); ch.writeUInt16LE(20, 4); ch.writeUInt16LE(20, 6); ch.writeUInt16LE(flags, 8);
        ch.writeUInt16LE(method, 10); ch.writeUInt32LE(crc, 16); ch.writeUInt32LE(csize >>> 0, 20);
        ch.writeUInt32LE(usize >>> 0, 24); ch.writeUInt16LE(name.length, 28);
        ch.writeUInt32LE(e.localOffset ?? offset, 42);
        locals.push(lh, name, comp);
        centrals.push(ch, name);
        offset += 30 + name.length + comp.length;
    }
    const cd = Buffer.concat(centrals);
    const eocd = Buffer.alloc(22);
    const n = opts.count ?? entries.length;
    eocd.writeUInt32LE(0x06054b50, 0); eocd.writeUInt16LE(n, 8); eocd.writeUInt16LE(n, 10);
    eocd.writeUInt32LE(cd.length, 12); eocd.writeUInt32LE(opts.cdOffset ?? offset, 16);
    return Buffer.concat([...locals, cd, eocd]);
}

const big = Buffer.alloc(300000, 'abcdefgh'); // compresses well; longer than the 32 KB window
const noise = require('crypto').randomBytes(50000); // does not compress
const cases = {
    'ok-simple': [zip([{ name: 'Info.dat', data: '{"a":1}' }, { name: 'Expert.dat', data: big }]), 'ok 2 0'],
    'ok-stored': [zip([{ name: 'song.egg', data: big, method: 0 }]), 'ok 1 0'],
    'ok-nested-dirs': [zip([{ name: 'map/', data: '', method: 0 }, { name: 'map/Info.dat', data: 'x' },
        { name: 'map/sub/Hard.dat', data: 'y' }]), 'ok 2 1'],
    'slip': [zip([{ name: '../../evil1.txt', data: 'a' }, { name: '/abs/evil2.txt', data: 'b' },
        { name: '..\\..\\evil3.txt', data: 'c' }, { name: 'sub/../../evil4.txt', data: 'd' },
        { name: 'C:\\evil5.txt', data: 'e' }]), 'ok 5 0'],
    'dot-names': [zip([{ name: '.', data: 'a' }, { name: 'x/..', data: 'b' }, { name: 'dir/', data: '', method: 0 },
        { name: 'real.txt', data: 'c' }]), 'ok 1 3'],
    'duplicate': [zip([{ name: 'a.txt', data: 'first' }, { name: 'sub/a.txt', data: 'second' }]), 'ok 1 1'],
    'nul-in-name': [zip([{ name: 'a\u0000b.txt', data: 'x' }, { name: 'ok.txt', data: 'y' }]), 'ok 1 1'],
    'bad-crc': [zip([{ name: 'a.txt', data: 'hello', crc: 0x12345678 }]), 'err CRC mismatch'],
    'encrypted': [zip([{ name: 'a.txt', data: 'hello', flags: 0x801 }]), 'err encrypted'],
    'bzip2': [zip([{ name: 'a.txt', data: 'hello', method: 12 }]), 'err method 12'],
    'more-than-declared': [zip([{ name: 'a.txt', data: big, usize: 1000 }]), 'err more data than the zip says'],
    'less-than-declared': [zip([{ name: 'a.txt', data: 'hello', usize: 10 }]), 'err the zip says'],
    'too-large': [zip([{ name: 'a.txt', data: 'x', usize: 600 * 1024 * 1024 }]), 'err too large'],
    'corrupt-deflate': [zip([{ name: 'a.txt', data: 'hello', raw: Buffer.from([0xff, 0xff, 0xff, 0xff]) }]), 'err corrupt'],
    'cut-deflate': [zip([{ name: 'a.txt', data: big, raw: zlib.deflateRawSync(big).subarray(0, 100) }]), 'err'],
    'stored-size-mismatch': [zip([{ name: 'a.txt', data: 'hello', method: 0, usize: 4 }]), 'err stored entry'],
    'zip64-marker': [zip([{ name: 'a.txt', data: 'hello', usize: 0xffffffff }]), 'err zip64'],
    'bad-local-offset': [zip([{ name: 'a.txt', data: 'hello', localOffset: 5 }]), 'err bad local header'],
    'empty': [zip([]), 'err no files'],
    'not-a-zip': [Buffer.from('this is not a zip file at all, just text'.repeat(3)), 'err not a zip'],
    'truncated': [zip([{ name: 'a.txt', data: noise }]).subarray(0, 20000), 'err not a zip'],
};

const out = process.argv[2];
if (!out) throw new Error('usage: node tools/make-test-zips.js <out dir>');
fs.mkdirSync(out, { recursive: true });
const lines = [];
for (const [name, [buf, expect]] of Object.entries(cases)) {
    fs.writeFileSync(path.join(out, name + '.zip'), buf);
    lines.push(`${name}.zip\t${expect}`);
}
fs.writeFileSync(path.join(out, 'expect.tsv'), lines.join('\n') + '\n');
console.log(`${lines.length} test zips in ${out}`);
