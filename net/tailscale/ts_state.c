/* Tailscale state machine + credential redaction (net/tailscale).
 *
 * Pure logic: no settings, no threads, no sockets. It is what the host suite
 * (tests/host/tailscale) proves, and tailscale.c drives it.
 *
 * Rules under test:
 *   - disabled unless the setting says enabled or the user asked for `up`;
 *   - transitions never skip: disabled -> disconnected -> connecting ->
 *     connected, and any failure returns to disconnected;
 *   - connecting without an auth key can never be entered (it would talk to
 *     the control plane unauthenticated);
 *   - redaction replaces values of secret-looking keys before anything is
 *     printed, including a key split across a chunk boundary. */
#include "cz/tailscale.h"
#include "ts_priv.h"
#include <string.h>
#include <stdio.h>

const char *cz_ts_state_name(cz_ts_state_t s)
{
    switch (s) {
    case CZ_TS_DISABLED:     return "disabled";
    case CZ_TS_DISCONNECTED: return "disconnected";
    case CZ_TS_CONNECTING:   return "connecting";
    case CZ_TS_CONNECTED:    return "connected";
    default:                 return "unknown";
    }
}

bool ts_transition_ok(cz_ts_state_t from, cz_ts_state_t to)
{
    switch (to) {
    case CZ_TS_DISABLED:
        /* Only from a stopped client; never while a session is live. */
        return from != CZ_TS_CONNECTED;
    case CZ_TS_DISCONNECTED:
        return true;                       /* stop or failure from anywhere */
    case CZ_TS_CONNECTING:
        return from == CZ_TS_DISCONNECTED; /* a fresh attempt only */
    case CZ_TS_CONNECTED:
        return from == CZ_TS_CONNECTING;   /* must pass through connecting */
    default:
        return false;
    }
}

int ts_apply_transition(ts_ctx_t *t, cz_ts_state_t to, const char *why)
{
    if (!ts_transition_ok(t->state, to)) {
        if (why && *why)
            snprintf(t->last_error, sizeof(t->last_error), "%.47s", why);
        return -CZ_EINVAL;
    }
    /* Leaving the tunnel clears the address and the peer table: a later map
     * repopulates it, so status can never show a stale 100.x.y.z. */
    if (to != CZ_TS_CONNECTED) {
        t->vpn_ip = 0;
        if (to != CZ_TS_CONNECTING)
            ts_peer_table_clear(t);
    }
    t->state = to;
    if (why && *why)
        snprintf(t->last_error, sizeof(t->last_error), "%.47s", why);
    else
        t->last_error[0] = '\0';
    return 0;
}

/* ---- redaction ------------------------------------------------------------
 * Secrets appear as JSON ("AuthKey":"...") or as settings/console arguments
 * ("authkey=...", "--auth-key ..."). Values are replaced in place with
 * <redacted> without revealing length. */
static const char *SECRET_KEYS[] = {
    "authkey", "auth_key", "authkeyresponse", "nodekeychallengereponse",
    "private key", "privatekey", "machinekey", "token",
};

static bool key_is_secret(const char *word, size_t len)
{
    char lower[24];
    if (len == 0 || len >= sizeof(lower))
        return false;
    for (size_t i = 0; i < len; i++) {
        char c = word[i];
        if (c >= 'A' && c <= 'Z')
            c += 32;
        /* CLI long options spell these with dashes (--auth-key), JSON and Go
         * use underscores; both name the same secret. */
        if (c == '-')
            c = '_';
        lower[i] = c;
    }
    lower[len] = '\0';
    for (unsigned i = 0; i < sizeof(SECRET_KEYS) / sizeof(SECRET_KEYS[0]); i++)
        if (strcmp(lower, SECRET_KEYS[i]) == 0)
            return true;
    /* tailscale.authkey on a console line */
    return strcmp(lower, "tailscale.authkey") == 0;
}

/* Skip one value: quoted text (JSON), or a run of non-space characters. */
static size_t value_span(const char *s, size_t len)
{
    if (len && s[0] == '"') {
        for (size_t i = 1; i < len; i++)
            if (s[i] == '"')
                return i + 1;
        return len;                        /* unterminated: take the rest */
    }
    size_t i = 0;
    while (i < len && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != ',')
        i++;
    return i;
}

#define REDACT_MARK "<redacted>"

/* Read one key name: letters/digits and . _ - , and for a quoted JSON key also
 * single spaces (Tailscale's JSON really uses "Private key"). Returns the end
 * offset and whether the name came out of quotes. */
static size_t read_key_name(const char *line, size_t len, size_t start,
                            bool quoted, size_t *name_end)
{
    size_t i = start;
    while (i < len) {
        char c = line[i];
        if (isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')
            i++;
        else if (quoted && c == ' ' && i + 1 < len &&
                 (isalnum((unsigned char)line[i + 1]) || line[i + 1] == '-'))
            i++;                      /* "Private key" keeps its space */
        else
            break;
    }
    *name_end = i;
    return i - start;
}

/* Scan one secret assignment starting at line[i]. Forms recognised:
 *   "AuthKey":"value"        JSON, quoted key
 *   authkey=value / authkey: value
 *   --auth-key value         a long option with a separate value word
 * Sets val_at (first byte of the value) and the matched name length.
 * Returns false when this is not such an assignment or not a secret name. */
static bool scan_secret_at(const char *line, size_t len, size_t *i,
                           size_t *val_at, size_t *word_len)
{
    if (!isalpha((unsigned char)line[*i]))
        return false;
    bool quoted = (*i > 0 && line[*i - 1] == '"');
    size_t start = *i;
    size_t name_end;
    *word_len = read_key_name(line, len, start, quoted, &name_end);
    if (*word_len == 0)
        return false;

    /* A CLI long option needs its dashes trimmed before the name can compare
     * against the secret list; skip the dashes first instead of treating a
     * '-' as part of the value separator. */
    size_t dash_before = 0;
    if (!quoted) {
        size_t b = start;
        while (b > 0 && line[b - 1] == '-') {
            b--;
            dash_before++;
        }
    }

    size_t j = name_end;
    bool sep_equals_or_colon = false;
    if (quoted) {                                  /* closing quote, then ':' */
        if (j < len && line[j] == '"')
            j++;
        while (j < len && line[j] == ' ')
            j++;
        if (j >= len || line[j] != ':')
            return false;
        j++;
        while (j < len && (line[j] == ' ' || line[j] == '\t'))
            j++;
        sep_equals_or_colon = true;
    } else if (j < len && (line[j] == ':' || line[j] == '=')) {
        j++;
        while (j < len && (line[j] == ' ' || line[j] == '\t'))
            j++;
        sep_equals_or_colon = true;
    } else if (dash_before > 1) {
        /* --auth-key <value>: exactly one whitespace run separates them. */
        if (j >= len || (line[j] != ' ' && line[j] != '\t'))
            return false;
        while (j < len && (line[j] == ' ' || line[j] == '\t'))
            j++;
        sep_equals_or_colon = true;
    } else {
        return false;
    }

    /* Compare the bare name: a long option spells it with dashes before the
     * letter we started at, so the name begins exactly at start. */
    (void)dash_before;
    if (!key_is_secret(&line[start], *word_len))
        return false;
    (void)sep_equals_or_colon;
    *val_at = j;
    return true;
}

/* Replace the value at val_at with REDACT_MARK; returns the new length. */
static size_t mask_value(char *line, size_t len, size_t val_at, size_t val_len)
{
    const size_t mark_len = sizeof(REDACT_MARK) - 1;
    if (val_at + val_len > len)
        val_len = len - val_at;
    memmove(line + val_at + mark_len, line + val_at + val_len,
            len - val_at - val_len);
    memcpy(line + val_at, REDACT_MARK, mark_len);
    return val_at + mark_len + (len - val_at - val_len);
}

int cz_ts_redact(char *line, size_t len)
{
    if (!line || !len)
        return 0;
    int hits = 0;

    for (size_t i = 0; i + 1 < len; i++) {
        size_t val_at, word_len;
        if (!scan_secret_at(line, len, &i, &val_at, &word_len))
            continue;
        size_t vlen = value_span(&line[val_at], len - val_at);
        if (vlen == 0)
            continue;
        len = mask_value(line, len, val_at, vlen);
        hits++;
        i = val_at + (sizeof(REDACT_MARK) - 2); /* continue after the marker */
    }
    return hits;
}

#define VALID_US  (1704067200ull * 1000000u)            /* 2024 */

/* The handshake time in microseconds: wall_us, or later when that is not after *last. */
u64 ts_stamp_us(i64 wall_us, u64 boot_us, u64 *last)
{
    u64 us = wall_us > 0 && (u64)wall_us >= VALID_US ? (u64)wall_us : 1000000000000ull * 1000000u + boot_us;
    if (us <= *last)
        us = *last + 1u;
    return *last = us;
}

/* TAI64N as other WireGuards write it: 2^62 + 10 + seconds, then nanoseconds.  Big endian,
 * because peers compare the bytes: the other way round every 256 s went back in time. */
void ts_stamp_bytes(u64 us, u8 out[12])
{
    const u64 secs = 0x400000000000000aull + us / 1000000u;
    const u32 nanos = (u32)(us % 1000000u) * 1000u;
    for (int i = 0; i < 8; i++)
        out[i] = (u8)(secs >> (56 - 8 * i));
    for (int i = 0; i < 4; i++)
        out[8 + i] = (u8)(nanos >> (24 - 8 * i));
}
