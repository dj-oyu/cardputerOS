/* CardputerOS configuration for Mbed TLS 3.6.2 (third_party/mbedtls).
 *
 * A minimal TLS CLIENT for the Tailscale control plane (net/tailscale):
 *   * TLS 1.2 with ECDHE (X25519 / P-256) + ECDSA server keys, and the AEAD
 *     suites ChaCha20-Poly1305 and AES-256-GCM, plus AES-CBC/HMAC-SHA256.
 *   * X.509 CA verification of the peer certificate (PEM or DER).
 *   * No PSA core, no entropy module, no threading, no filesystem, no
 *     gettimeofday(): randomness arrives from the application through
 *     mbedtls_ssl_conf_rng() / mbedtls_ctr_drbg_seed(), which are wired to
 *     cz_random_bytes() by net/tailscale.
 *
 * TLS 1.3 is deliberately OFF: in Mbed TLS 3.6 the TLS 1.3 key schedule calls
 * psa_key_derivation_* / psa_import_key() unconditionally, so enabling
 * MBEDTLS_SSL_PROTO_TLS1_3 would also require MBEDTLS_PSA_CRYPTO_C (+14 files
 * including psa_crypto.c) and an MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG hook.  This
 * tree vendors the PSA-free closure only; docs/modules/tailscale.md records
 * that choice.  Tailscale's control plane negotiates TLS 1.2 today, so the
 * client works without it.
 *
 * Everything not listed below stays undefined: Mbed TLS reads exactly one
 * config header (build_info.h includes MBEDTLS_CONFIG_FILE), so the absence
 * of a macro means the feature is compiled out. */
#ifndef CZ_MBEDTLS_CONFIG_H
#define CZ_MBEDTLS_CONFIG_H

/* ---- entropy ------------------------------------------------------------
 * No MBEDTLS_ENTROPY_C / MBEDTLS_NO_PLATFORM_ENTROPY: the entropy module
 * would pull Unix poll(). The caller seeds CTR-DRBG itself from
 * cz_random_bytes(). */
#define MBEDTLS_CTR_DRBG_C

/* ---- symmetric cipher + AEAD --------------------------------------------- */
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C                 /* AES-GCM suites */
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CIPHER_MODE_CBC       /* AES-CBC + HMAC suites */
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C          /* ChaCha20-Poly1305 suites */

/* ---- hashes and MAC ------------------------------------------------------ */
#define MBEDTLS_MD_C                  /* HMAC for the CBC suites */
#define MBEDTLS_SHA256_C              /* SHA-256 and SHA-224 */
#define MBEDTLS_SHA512_C              /* SHA-384/512 (PRF for TLS 1.2) */
#define MBEDTLS_SHA256_USE_A64_CRYPTO_IF_AVAILABLE
#define MBEDTLS_SHA512_USE_A64_CRYPTO_IF_AVAILABLE

/* ---- big numbers and elliptic curve key exchange ------------------------- */
#define MBEDTLS_BIGNUM_C              /* mbedtls_mpi; prerequisite of ECP */
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C               /* verifies the server's ECDSA cert */
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED

/* ---- certificate handling ------------------------------------------------- */
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PK_ECRYPTO            /* ECP part of pk, auto-adjusted */
#define MBEDTLS_OID_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_PEM_PARSE_C           /* CA bundles on the SD card */
#define MBEDTLS_BASE64_C
#define MBEDTLS_X509_USE_C            /* not auto-enabled; needed by crt parse */
#define MBEDTLS_X509_CRT_PARSE_C

/* ---- TLS client ----------------------------------------------------------- */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_SSL_SRV_C
#define MBEDTLS_X509_CRL_PARSE_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_ECP_DP_SECP521R1_ENABLED
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#endif
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_RENEGOTIATION     /* re-handshake on long-lived sessions */

/* TLS 1.3 stays off — see the header comment for the PSA requirement. */
/* #define MBEDTLS_SSL_PROTO_TLS1_3 */
/* #define MBEDTLS_PSA_CRYPTO_C */
/* #define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG */

/* No session tickets (client-only builds lose ssl_ticket.c through
 * config_adjust_ssl.h), no timing, no net_sockets, no debug logs, no FS. */

/* Keep peer certificate for hostname verification after the handshake. */
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE

/* Without a Node runtime, MBEDTLS_HAVE_TIME / HAVE_TIME_DATE stay undefined, so no
 * time()/gettimeofday() reference and certificate validity dates are not
 * checked in library code. net/tailscale checks them against the RTC if it
 * has one (cz_rtc_now). */

/* Memory: mbedtls_calloc/mbedtls_free map to calloc/free, which lib/libc
 * provides (kernel heap). platform.c stays compiled out. */
#endif /* CZ_MBEDTLS_CONFIG_H */
