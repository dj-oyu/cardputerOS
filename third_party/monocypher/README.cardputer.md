Monocypher 4.0.2 (https://github.com/LoupVaillant/Monocypher, tag 4.0.2,
tarball sha256 bc1ca30b1b2654e4e7daf2492c0d204200e55137f23fda6b7142fd7d523bd6b4).
License: BSD-2-Clause OR CC0-1.0 (LICENCE.md).

Files copied verbatim from src/ and src/optional/; the only change is the
version string ("__git__" -> "4.0.2", which upstream dist.sh also does).
Used by lib/crypto (curve25519.c) for X25519 and Ed25519 (RFC 8032, SHA-512).
Built as its own module (module.json); unused parts (Argon2, BLAKE2b,
Elligator, ...) are dropped by --gc-sections.
