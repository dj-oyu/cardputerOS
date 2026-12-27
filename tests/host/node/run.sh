#!/bin/sh
# Host tests of lib/node/pki.c (PEM, certificate revocation lists, the check of the path) with
# ASan/UBSan.  Needs openssl; the keys are made for the run.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/node/host}
CC=${CC:-cc}
cd "$ROOT"
mkdir -p "$OUT/br" "$OUT/pki"
for f in $(python3 -c "import json; print(*(s.split('bearssl/src/')[1] for s in json.load(open('lib/bearssl/module.json'))['sources']))"); do
    o="$OUT/br/$(echo "$f" | tr / _).o"
    [ -f "$o" ] || echo "$f $o"
done | xargs -r -P 8 -L 1 sh -c "$CC -std=gnu11 -O2 -w -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_RDRAND=0 -Ithird_party/bearssl/inc -Ithird_party/bearssl/src -c third_party/bearssl/src/\$0 -o \$1"
$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DPKI_TEST -Iinclude -Ithird_party/bearssl/inc -Ilib/node lib/node/pki.c tests/host/node/test_pki.c \
    "$OUT"/br/*.o -o "$OUT/test_pki"

cd "$OUT/pki"
rm -rf ./*
cat > ca.cnf <<C
[ca]
default_ca = d
[d]
database = index
crlnumber = number
default_md = sha256
default_crl_days = 30
[limited]
issuingDistributionPoint = critical,onlyuser:TRUE
[ca_ext]
basicConstraints = critical,CA:TRUE
[leaf_ext]
basicConstraints = critical,CA:FALSE
subjectAltName = DNS:good.test
C
: > index; echo 01 > number
q() { openssl "$@" 2>/dev/null; }
key() { case $1 in rsa*) q genrsa -out "$1.key" 2048 ;; *) q ecparam -name prime256v1 -genkey -noout -out "$1.key" ;; esac; }
for ca in ec rsa; do
    key $ca; key $ca-mid; key $ca-leaf
    q req -x509 -new -key $ca.key -subj "/CN=$ca root" -days 60 -config /dev/null -extensions v3 -out $ca.pem \
        -addext basicConstraints=critical,CA:TRUE || \
    q req -x509 -new -key $ca.key -subj "/CN=$ca root" -days 60 -addext basicConstraints=critical,CA:TRUE -out $ca.pem
    q req -new -key $ca-mid.key -subj "/CN=$ca mid" -out r
    q x509 -req -in r -CA $ca.pem -CAkey $ca.key -set_serial 0x0a11 -days 50 -extfile ca.cnf -extensions ca_ext -out $ca-mid.pem
    q req -new -key $ca-leaf.key -subj "/CN=good.test" -out r
    q x509 -req -in r -CA $ca-mid.pem -CAkey $ca-mid.key -set_serial 0x00c0ffee -days 40 -extfile ca.cnf -extensions leaf_ext -out $ca-leaf.pem
    cat $ca-leaf.pem $ca-mid.pem > $ca-chain.pem
    crl() { q ca -config ca.cnf -gencrl -cert "$1.pem" -keyfile "$1.key" -out "$2" $3 $4; }
    : > index
    crl $ca $ca-empty.crl
    crl $ca-mid $ca-mid-empty.crl
    crl $ca-mid $ca-limited.crl -crlexts limited
    printf 'R\t400101000000Z\t250101000000Z\t0A11\tunknown\t/CN=x\n' > index
    crl $ca $ca-mid-revoked.crl
    printf 'R\t400101000000Z\t250101000000Z\t07\tunknown\t/CN=y\nR\t400101000000Z\t250101000000Z\tC0FFEE\tunknown\t/CN=x\n' > index
    crl $ca-mid $ca-leaf-revoked.crl
done
# a list in the name of "ec mid", signed with another key
key fake
q req -x509 -new -key fake.key -subj "/CN=ec mid" -days 60 -out fake.pem
: > index
q ca -config ca.cnf -gencrl -cert fake.pem -keyfile fake.key -out fake.crl
cd "$ROOT"
"$OUT/test_pki" "$OUT/pki"
