// HTTPS test server for the extra-root check (PLAN step 2b). Serves "ok <name>" on two ports, each with a chain
// from tools/make-test-ca.sh: 8443 = rsa, 8444 = ecdsa. Usage: node tools/test-https-server.js <dir from make-test-ca>
'use strict';
const fs = require('fs');
const https = require('https');
const path = require('path');

const dir = process.argv[2];
if (!dir) {
    console.error('usage: node tools/test-https-server.js <dir>');
    process.exit(1);
}
for (const [name, port] of [['rsa', 8443], ['ecdsa', 8444]]) {
    const opts = {
        key: fs.readFileSync(path.join(dir, name, 'leaf.key')),
        cert: fs.readFileSync(path.join(dir, name, 'chain.pem')),
    };
    https.createServer(opts, (req, res) => {
        console.log(`${name}: ${req.socket.remoteAddress} ${req.method} ${req.url} (${req.headers['user-agent']})`);
        res.writeHead(200, { 'Content-Type': 'text/plain' });
        res.end(`ok ${name}\n`);
    }).on('tlsClientError', (err, socket) => {
        console.log(`${name}: TLS error from ${socket.remoteAddress}: ${err.message}`);
    }).listen(port, () => console.log(`${name} chain on port ${port}`));
}
