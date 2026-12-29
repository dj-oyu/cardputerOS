# tls: TLS client, certificates, HTTP(S) client

Owner: `net/tls` (BearSSL in `third_party/bearssl`, vendored by `tools/bearssl.py`). Contract:
`include/cz/tls.h`. Users: the shell commands `tls`, `wget`, `curl`; online updates
(`services/update/ota.c`).

## Files

| File | What |
|---|---|
| `tls.c` | the public API: one hello for both versions, the handover to BearSSL for TLS 1.2 (`run_until()` drives its engine), the second connection of `cz_tls_connect`, error texts, `cz_tls_info` |
| `tls13.c`, `tls13.h` | the TLS 1.3 client (RFC 8446): handshake, record layer, KeyUpdate, alerts. It does its I/O through callbacks, so the host tests run it without sockets |
| `tls13_keys.c` | HKDF key schedule, record protection, CertificateVerify |
| `ca.c` | trust anchors from `/sd/system/certs` |
| `tls_util.c` | the accept-anything X.509 engine (`CZ_TLS_INSECURE`), the IP address check, cipher suite names, the elliptic curve implementation |
| `http.c` | HTTP/1.1 client over TCP or TLS: methods, request bodies, redirects, kept connections |
| `inflate.c` | streaming gzip / zlib / raw deflate decoder; `inflate_zlib_prefix` for zlib data inside a Git pack (czgit) |
| `cmds.c` | `tls`, `wget`, `curl` |

## TLS 1.3

* Suites: ChaCha20-Poly1305 (NEON, `lib/crypto`), AES-128-GCM and AES-256-GCM (BearSSL,
  constant time). The hello carries an X25519 share; P-256, P-384 and P-521 go through a
  HelloRetryRequest.
* CertificateVerify: ECDSA with P-256, P-384 and P-521, RSA-PSS (RSAE) with SHA-256/384/512.
  PKCS#1 and SHA-1 signatures are refused there. The certificate chain goes through the same
  BearSSL X.509 engine and trust anchors as with TLS 1.2.
* Middlebox compatibility mode (session id, one ChangeCipherSpec), record padding, KeyUpdate in
  both directions (and our own after many records), split and merged handshake messages. An
  optional request for a client certificate is answered with an empty one.
* Every message is parsed strictly: unknown or repeated extensions, values we did not offer,
  trailing bytes, messages across a key change and a second HelloRetryRequest end the connection
  with the alert the RFC names. Finished is compared in constant time; secrets are wiped.
* Limits: 16 KiB per handshake message, 128 KiB for the certificates, 64 records in a row without
  data.
* Not there: resumption (tickets are read and dropped), early data, client certificates.

## Version selection

One ClientHello offers TLS 1.3 and 1.2, with the BearSSL suites in its 1.2 part. When the server
picks 1.2, BearSSL's engine takes over **on the same connection**: it makes its own hello, which
is thrown away, its client random and transcript hash are replaced by those of the hello that was
sent, and the bytes received so far are replayed into it. So `cz_tls_client()`, which is given one
connected socket, reaches servers of both versions. The hello only has extensions
whose answers BearSSL understands (no extended master secret, no ALPN).

Two kinds of TLS 1.2 servers need a hello that offers nothing newer; `cz_tls_connect()` connects a second
time for them, `cz_tls_client()` fails:

* those that answer with a `protocol_version` alert;
* those that sign the TLS 1.2 key exchange with RSA-PSS because the hello offers it (RFC 8446
  4.2.3 allows that; OpenSSL does it when it prefers its own order). BearSSL cannot check such
  a signature. PKCS#1 stands before PSS in our list, which avoids it with most servers.

`cz_tls_connect()` remembers up to 8 such hosts until the next boot. Any other failure
(certificate, signature, decryption, other alerts) is final. The downgrade mark in the server's random (RFC 8446
4.1.3) is checked in the first hello and after the second handshake: a server that knows TLS 1.3
cannot be pushed down to 1.2 by somebody in between. `CZ_TLS_NO_13` and `CZ_TLS_NO_12` allow one version only.

## Profile

* TLS 1.2 (BearSSL): ECDHE with X25519, P-256, P-384, P-521, or RSA key exchange for old servers.
  ChaCha20-Poly1305, AES-GCM, AES-CCM (ECDSA), and AES-CBC with SHA-2 / SHA-1 for old servers. No
  3DES, no static ECDH. No TLS 1.0/1.1. The order prefers ChaCha20 (no AES hardware on
  the Cortex-A53 cores of the BCM2710A1: the constant-time AES is slower).
* Certificates: BearSSL's "minimal" X.509 engine: the path to a trust anchor, validity dates
  against the wall clock, the server name (SAN DNS names, wildcards, else the CN), key usage;
  RSA up to 4096 bits and ECDSA.
* **Servers addressed by IP** (`https://192.0.2.1/`): no SNI (RFC 6066 forbids it), and
  BearSSL's engine matches DNS names only. The chain is validated without a name and a wrapper
  (`tls_x509_ip_t`) then requires the address among the server certificate's subjectAltName
  **iPAddress** entries (RFC 6125 6.2). A DNS name or CN that spells the address does not count,
  as in browsers. IPv4 and IPv6.
* The clock: without a plausible wall clock (before 2025, no NTP yet) a verified connection fails
  with "the clock is not set". `CZ_TLS_NO_TIME` skips the dates; `CZ_TLS_INSECURE` skips all checks
  (`-k` in the commands).
* Memory: about 41 KiB per connection, most of it the record buffers, and as much again for each kept one; the trust anchors are shared (~60 KiB for ~150 of them).
* The arithmetic of a handshake (key exchange, signatures) runs on a worker core if one is free (`cz_offload()`, `tls_util.c`); the thread waits, so the system stays
  responsive. So does the parsing of the trust anchors at the first connection (0.25 s; `cz_away()`). The gain in handshake time has not been measured on the device.
* Randomness: 32 bytes of `cz_random_bytes()` per connection seed the engine's HMAC-DRBG.
* `cz_tls_last_error()` and `cz_http_last_error()` are one record each for the whole system: read
  them right after the failing call.

## Trust anchors (`ca.c`)

Every `*.pem`, `*.crt` and `*.cer` in `/sd/system/certs`: PEM (one or many certificates per file)
or a single DER certificate. `ca-bundle.pem` (Mozilla's list as packaged by curl, MPL-2.0 data)
is downloaded by `tools/fetch_firmware.py` (group `certs`, pinned SHA-256) and copied to the card
by `tools/mkimage.py`; it is not in the repository. Loaded on the first connection, kept until
`tls ca reload`; only the name and public key of each certificate are kept.

## HTTP client (`http.c`)

`cz_http_get(url, req)` is a plain GET; `cz_http_request(url, req, opts)` adds the method, the
request body (memory, a file or a callback, the last one also chunked), compression, response headers,
error bodies and a size limit (`cz_http_opts_t`). `cz_http_get_buf` (whole body, capped),
`cz_http_get_file` and `cz_http_request_file` (written to `PATH.part`, renamed when complete) are
the conveniences. The body goes to `on_data` in pieces; `on_progress` can cancel. A status other
than 2xx returns `-CZ_EPROTO` with `req->status` set, without the body (unless `CZ_HTTP_ERROR_BODY`).

* **Redirects**: 301/302/303/307/308, up to 5, URLs up to 2048 bytes (GitHub's long signed storage
  URLs fit). 303, and 301/302 after a POST, continue with a GET without the body; the others repeat method and
  body. On the way to another scheme, host or port the caller's `Authorization`,
  `Proxy-Authorization`, `Cookie` and `Host` lines are dropped, for the rest of the chain. A
  redirect from https to http is followed.
* **Kept connections**: up to 4, used again for the same scheme, host, port and TLS flags. The thread
  `http-idle` exists only while there are any and sleeps on their sockets, without a timer: it
  closes a connection when the server does. One that is older than 30 s, or from before a change of the
  local address, is closed by the next request; `tls ca reload` and `cz_http_close_idle()` close all. A kept connection
  that turns out to be dead is replaced once, for idempotent methods only: a POST fails instead of
  being sent twice.
* **Compression**: `CZ_HTTP_COMPRESSED` sends `Accept-Encoding: gzip, deflate` and decompresses
  with a fixed 32 KiB window. CRC-32 and length (gzip) or Adler-32 (zlib) are checked.
  `max_body` counts decompressed bytes. Off by default (`identity` is asked for): file downloads
  keep their known length for the progress bar.
* **Parsing** is strict where a mistake would mix up messages: conflicting lengths, bad chunk sizes and
  transfer codings other than `chunked` are errors. Response headers: 2 KiB per line, a limit for all.
  URLs with a user name, spaces or control characters are refused.
* A body without a length ends when the connection does. Over HTTPS that also counts without a
  `close_notify`, so such a body can be cut short unnoticed; the updates check a SHA-256.

## Shell

| Command | |
|---|---|
| `tls [-k] [-t] [-2\|-3] HOST[:PORT]` | handshake test: version, suite, curve, time, the server certificate's subject, whether the chain was verified; `-2` / `-3`: only that version |
| `tls ca [reload]` | the number of trust anchors (and reload them from the card) |
| `wget [-k] URL [-O FILE]` | download to a file (default: the URL's last component) with progress |
| `curl [options] URL` | print the body, also that of an error (exit status 1). `-o FILE`; `-i` / `-I` headers too / only (HEAD); `-X METHOD`; `-H 'Name: value'`; `-d DATA\|@FILE` a form; `--data-binary DATA\|@FILE`; `--compressed`; `-k` |

## Tests

* `sh tests/host/tls/run.sh` (ASan/UBSan, about 30 s, loopback only, needs `openssl` and `python3`):
  * `test_tls13`: the client side of the RFC 8448 traces (simple, HelloRetryRequest with P-256,
    compatibility mode) byte for byte (`rfc8448_vectors.h`, made by `gen_rfc8448.py`); RSA-PSS
    and ECDSA signatures from OpenSSL; a scripted server that breaks the rules one at a time (the
    expected alert each time); 24000 mutated messages, a flipped bit in every byte and every
    truncation of the server's stream; tickets, KeyUpdate, padding, closing.
  * `test_inflate`: 600 zlib streams, 60000 damaged ones with zlib's verdict as the reference, every truncation, a bomb.
  * `interop.py`: `tls.c` and `http.c` with host sockets against `openssl s_server` and Python
    servers (`httpd.py`): all suites, curves and key types, both versions, certificate errors,
    downgrades, methods, bodies, redirects, kept and dead connections, broken responses.
* `tests/integration/test_tls13.py` `net.tls13` and `net.http`: the same servers from the emulator, with the
  `tls`, `wget` and `curl` commands, and that a kept connection causes no wakeups.
* `tests/integration/test_net.py` `net.tls` (area `net`): a test CA made with the host's
  `openssl` goes to `/sd/system/certs`; host HTTPS servers (Python `ssl`) with three
  certificates: the address as an IP SAN (accepted: `tls` verified, a 2.4 MB `wget` intact, `curl
  -I`), `wrong.example` (refused; `wget -k` works) and the address as a DNS SAN (refused). With
  the CA file removed and `tls ca reload`, the good server is refused too.
* `net.ota` downloads through `cz_http_get` (plain HTTP).
* Manual: `wget` of a GitHub release asset (two redirects to signed storage) in QEMU and on the
  device; `tls` against public servers on the device. On the device (run 38 in docs/HW_BRINGUP.md):
  `tls 1.1.1.1` and `tls 8.8.8.8` verified through their IP SANs, GitHub by address refused ("another
  server name") and accepted with `-k`, and a 2.5 MB release asset downloaded at about 700 KiB/s over
  WiFi with the right SHA-256.

## Limitations

* On the device, TLS 1.3 (581 ms handshake), `tls -2` and `curl -I --compressed` were checked in run 43; the speed of large
  downloads over 1.3, uploads and kept connections were not.
* Certificates signed with RSA-PSS and Ed25519 certificates are not supported (BearSSL's X.509 engine).
* No revocation checks (CRL / OCSP), no client certificates, no session resumption.
* HTTP/1.1 only: no HTTP/2, no proxies, no cookie store, no Brotli or zstd, no resumed downloads.
