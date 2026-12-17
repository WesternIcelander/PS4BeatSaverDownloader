// Mock BeatSaver for the HTTP 429 test (debug builds read /data/beatsaber/beatsaverdownloader/test-hosts):
//   api http://<this PC>:8429
//   cdn http://<this PC>:8429/cdn
// The first request of every path (query ignored) answers 429 "slow down"; later ones are passed on to BeatSaver
// (api.beatsaver.com, /cdn/... to r2cdn.beatsaver.com), with api and r2cdn URLs in API answers pointed back here. The map
// key 4290429 always answers 429, to see a request give up. Logs every request.
// Usage: node tools/mock-429.js [port]
'use strict';
const http = require('http');
const https = require('https');

const port = Number(process.argv[2] || 8429);
const seen = new Set();
const UA = 'BeatSaverDownloader-PS4/0.1 (429 test)';

function upstream(path) {
    return path.startsWith('/cdn/') ? 'https://r2cdn.beatsaver.com' + path.slice(4) : 'https://api.beatsaver.com' + path;
}

http.createServer((req, res) => {
    const path = req.url.split('?')[0];
    const always = path.includes('4290429');
    const first = !seen.has(path);
    seen.add(path);
    if (always || first) {
        console.log(`${new Date().toISOString().slice(11, 19)} 429 ${req.url}`);
        res.writeHead(429, { 'Content-Type': 'text/plain', 'Retry-After': '10' });
        res.end('Too Many Requests');
        return;
    }
    const url = upstream(req.url);
    console.log(`${new Date().toISOString().slice(11, 19)} --> ${url}`);
    https.get(url, { headers: { 'User-Agent': UA } }, (up) => {
        const type = up.headers['content-type'] || '';
        if (!type.includes('json')) { // zips: stream through
            res.writeHead(up.statusCode, { 'Content-Type': type, ...(up.headers['content-length'] ? { 'Content-Length': up.headers['content-length'] } : {}) });
            up.pipe(res);
            return;
        }
        let body = '';
        up.setEncoding('utf8');
        up.on('data', (d) => (body += d));
        up.on('end', () => {
            const host = `http://${req.headers.host}/cdn`;
            body = body.split('https://r2cdn.beatsaver.com').join(host).split('https://api.beatsaver.com').join(`http://${req.headers.host}`);
            res.writeHead(up.statusCode, { 'Content-Type': type, 'Content-Length': Buffer.byteLength(body) });
            res.end(body);
        });
    }).on('error', (e) => {
        res.writeHead(502);
        res.end(String(e));
    });
}).listen(port, '0.0.0.0', () => console.log(`mock 429 on port ${port}`));
