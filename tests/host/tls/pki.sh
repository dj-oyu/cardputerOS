#!/bin/sh
# A test CA, server certificates and signatures, made with openssl:  pki.sh DIR
# CZ_TEST_SAN adds names to the good certificates (",IP:10.0.2.2" for the emulator).
set -e
D=$1
rm -rf "$D"
mkdir -p "$D/sd/system/certs"
cd "$D"
q() { openssl "$@" 2>>openssl.log; }
q req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout ca.key -out ca.pem -days 3 \
    -subj "/CN=net-tls test CA" -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign
cp ca.pem sd/system/certs/
cert() { # name, subjectAltName, key options...
    n=$1; san=$2; shift 2
    q req "$@" -nodes -keyout "$n.key" -out "$n.csr" -subj "/O=net-tls/CN=$n"
    ku=digitalSignature
    case "$n" in (rsa*) ku=$ku,keyEncipherment ;; esac
    printf 'subjectAltName=%s\nkeyUsage=critical,%s\nextendedKeyUsage=serverAuth\n' "$san" "$ku" > "$n.ext"
    q x509 -req -in "$n.csr" -CA ca.pem -CAkey ca.key -CAcreateserial -out "$n.pem" -days 2 -extfile "$n.ext"
    openssl x509 -in "$n.pem" -outform DER -out "$n.crt.der"
    openssl pkey -in "$n.key" -outform DER -traditional -out "$n.key.der"
}
GOOD=DNS:server.example,DNS:*.wild.example,IP:127.0.0.1,IP:::1$CZ_TEST_SAN
cert p256 "$GOOD" -newkey ec -pkeyopt ec_paramgen_curve:prime256v1
cert p384 "$GOOD" -newkey ec -pkeyopt ec_paramgen_curve:secp384r1
cert p521 "$GOOD" -newkey ec -pkeyopt ec_paramgen_curve:secp521r1
cert rsa "$GOOD" -newkey rsa:2048
cert rsa2049 "$GOOD" -newkey rsa:2049
cert wrong DNS:wrong.example -newkey ec -pkeyopt ec_paramgen_curve:prime256v1
cert dnsip DNS:127.0.0.1 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1
# what a CertificateVerify signs (RFC 8446 4.4.3), for a transcript hash of 32 x 0x5a
python3 -I -c 'import sys; sys.stdout.buffer.write(b" " * 64 + b"TLS 1.3, server CertificateVerify\0" + b"\x5a" * 32)' > content
sig() { out=$1; key=$2; h=$3; shift 3; openssl dgst "-$h" -sign "$key.key" "$@" -out "sig-$out" content; }
sig p256 p256 sha256
sig p384 p384 sha384
sig p521 p521 sha512
pss() { sig "$1" "$2" "$3" -sigopt rsa_padding_mode:pss -sigopt "rsa_pss_saltlen:$4"; }
pss rsa-256 rsa sha256 32
pss rsa-384 rsa sha384 48
pss rsa-512 rsa sha512 64
pss rsa2049-256 rsa2049 sha256 32
pss rsa2049-512 rsa2049 sha512 64
pss rsa-salt20 rsa sha256 20
pss rsa-salt0 rsa sha256 0
sig rsa-pkcs1 rsa sha256
