#!/usr/bin/env bash
# Makes two throwaway certificate chains for testing extra root certificates on the console (PLAN step 2b):
#   rsa/:   RSA 2048 root -> RSA intermediate -> RSA leaf
#   ecdsa/: ECDSA P-384 root -> P-256 intermediate -> P-256 leaf (shaped like Let's Encrypt's ISRG X2 / YE chains)
# The leaf is for one IP address (the PC that runs tools/test-https-server.js).
# Usage: tools/make-test-ca.sh <out dir> <server ip>
# Keep the output out of the repo, and never install these roots anywhere but the test.
set -euo pipefail
out="$1"
ip="$2"
export MSYS_NO_PATHCONV=1

make_chain() {
    local dir="$out/$1" rootkey="$2" key="$3"
    mkdir -p "$dir"
    cd "$dir"
    openssl req -x509 -new -newkey "$rootkey" -nodes -keyout root.key -out root.pem -days 30 \
        -subj "/O=BeatSaverDownloader test/CN=BSD Test Root $1" \
        -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
    openssl req -new -newkey "$key" -nodes -keyout inter.key -out inter.csr \
        -subj "/O=BeatSaverDownloader test/CN=BSD Test Intermediate $1" 2>/dev/null
    printf "basicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n" > inter.ext
    openssl x509 -req -in inter.csr -CA root.pem -CAkey root.key -CAcreateserial -out inter.pem -days 30 \
        -extfile inter.ext 2>/dev/null
    openssl req -new -newkey "$key" -nodes -keyout leaf.key -out leaf.csr -subj "/CN=$ip" 2>/dev/null
    printf "basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=IP:%s\n" "$ip" > leaf.ext
    openssl x509 -req -in leaf.csr -CA inter.pem -CAkey inter.key -CAcreateserial -out leaf.pem -days 30 \
        -extfile leaf.ext 2>/dev/null
    cat leaf.pem inter.pem > chain.pem
    rm -f ./*.csr ./*.ext ./*.srl
    cd - >/dev/null
}

make_chain rsa rsa:2048 rsa:2048
mkdir -p "$out"
openssl ecparam -name secp384r1 -out "$out/p384.pem"
openssl ecparam -name prime256v1 -out "$out/p256.pem"
make_chain ecdsa "ec:$out/p384.pem" "ec:$out/p256.pem"
echo "made $out/rsa and $out/ecdsa for $ip"
