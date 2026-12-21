# tls: TLS client, certificates, HTTP(S) client

Owner: `net/tls` (BearSSL in `third_party/bearssl`, vendored by `tools/bearssl.py`). Contract:
`include/cz/tls.h`. Users: the shell commands `tls`, `wget`, `curl`; online updates
(`services/update/ota.c`).

## Files

| File | What |
|---|---|
| `tls.c` | TLS 1.2 client over `cz_sock_t`: BearSSL's engine driven by `run_until()` (records out with `cz_sock_write`, in with `cz_sock_read` and the caller's timeout); error texts; `cz_tls_info` |
| `ca.c` | trust anchors from `/sd/system/certs` |
| `tls_util.c` | the accept-anything X.509 engine (`CZ_TLS_INSECURE`), the IP address check, cipher suite names, the elliptic curve implementation |
| `http.c` | HTTP/1.1 GET over TCP or TLS: redirects, Content-Length and chunked bodies, one request per connection |
| `cmds.c` | `tls`, `wget`, `curl` |

## Profile

* TLS 1.2 only (no 1.0/1.1; BearSSL has no 1.3). ECDHE with X25519, P-256, P-384, P-521, or RSA key
  exchange for old servers. ChaCha20-Poly1305, AES-GCM, AES-CCM (ECDSA), and AES-CBC with SHA-2 /
  SHA-1 for old servers. No 3DES, no static ECDH. The order prefers ChaCha20 (no AES hardware on
  the Cortex-A53 cores of the BCM2710A1: the constant-time AES is slower).
* Certificates: BearSSL's "minimal" X.509 engine: the path to a trust anchor, validity dates
  against the wall clock, the server name (SAN DNS names, wildcards, else the CN), key usage;
  RSA up to 4096 bits and ECDSA.
* **Servers addressed by IP** (`https://192.0.2.1/`): no SNI (RFC 6066 forbids it), and
  BearSSL's engine matches DNS names only. The chain is validated without a name and a wrapper
  (`tls_x509_ip_t`) then requires the address among the server certificate's subjectAltName
  **iPAddress** entries (RFC 6125 6.2). A DNS name or CN that spells the address does not count,
  as in browsers. IPv4 only (the stack has no IPv6).
* The clock: without a plausible wall clock (before 2025, no NTP yet) a verified connection fails
  with "the clock is not set". `CZ_TLS_NO_TIME` skips the dates; `CZ_TLS_INSECURE` skips all checks
  (`-k` in the commands).
* Memory: one allocation per connection (~41 KiB: the 33 KiB bidirectional record buffer and the
  contexts); the trust anchors are shared (~60 KiB for ~150 of them).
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

`cz_http_get(url, req)`: GET with `Host`, `User-Agent: CardputerOS/<ver>`, `Accept-Encoding:
identity`, `Connection: close` and the caller's extra headers. Redirects 301/302/303/307/308, up to
5, URLs up to 2048 bytes (absolute, scheme-relative and relative `Location`s); GitHub's release
downloads redirect to long signed storage URLs, which fit. The body goes to `on_data` in pieces;
`on_progress` can cancel. A status other than 2xx returns `-CZ_EPROTO` with `req->status` set
and the body not delivered. `cz_http_get_buf` (whole body, capped) and `cz_http_get_file`
(written to `PATH.part`, renamed when complete) are the conveniences.

## Shell

| Command | |
|---|---|
| `tls [-k] HOST[:PORT]` | handshake test: version, suite, curve, time, the server certificate's subject, whether the chain was verified |
| `tls ca [reload]` | the number of trust anchors (and reload them from the card) |
| `wget [-k] URL [-O FILE]` | download to a file (default: the URL's last component) with progress |
| `curl [-k] [-i\|-I] URL [-o FILE]` | print the body (`-i`: the status, type and length first; `-I`: only those) |

## Tests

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

* TLS 1.2 only; servers that offer only TLS 1.3 fail ("the server wants a TLS version other
  than 1.2").
* No revocation checks (CRL / OCSP), no client certificates, no session resumption.
* HTTP: GET only, no keep-alive, no compression.
