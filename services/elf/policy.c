/* What an ELF app may touch on the card and in the settings.  Portable: no
 * I/O (tests/host/elf).
 *
 * FAT has more than one spelling for a name: case, 8.3 aliases (SYSTEM~1),
 * trailing dots and spaces that it drops, letters that fold to ASCII
 * (U+017F to S).  The rules compare names, so spellings that could stand for
 * another name are refused instead of being understood. */
#include "proc.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define DATA CZ_ELF_APP_DIR "/data"

bool policy_id_ok(const char *id)
{
    if (!((id[0] >= 'a' && id[0] <= 'z') || (id[0] >= '0' && id[0] <= '9')))
        return false;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' ||
              (*p == '.' && p[1] && p[1] != '.')))
            return false;
    return true;
}

/* one component of a normalised path */
static bool name_ok(const char *s, size_t n)
{
    if (!n || n > 255 || s[n - 1] == '.' || s[n - 1] == ' ' || s[0] == ' ')
        return false;
    for (size_t i = 0; i < n; i++) {
        u8 c = (u8)s[i], d = i + 1 < n ? (u8)s[i + 1] : 0, e = i + 2 < n ? (u8)s[i + 2] : 0;
        if (c < 0x20 || c == 0x7f || strchr("\\:*?\"<>|", c))
            return false;
        if (c == '~' && d >= '0' && d <= '9')
            return false;                              /* could be the 8.3 alias of another name */
        if ((c == 0xC4 && (d == 0xB0 || d == 0xB1)) || (c == 0xC5 && d == 0xBF) ||
            (c == 0xE2 && d == 0x84 && (e == 0xAA || e == 0xAB)) || c == 0xC0 || c == 0xC1)
            return false;                              /* folds to I, S, K; overlong ASCII */
    }
    return true;
}

/* path == dir or below it, without regard to case */
static bool inside(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    return !strncasecmp(path, dir, n) && (path[n] == 0 || path[n] == '/');
}

static void data_dir(const char *id, char out[64]) { snprintf(out, 64, DATA "/%s", id); }

bool policy_own(const char *id, const char *path)
{
    char own[64];
    data_dir(id, own);
    return inside(path, own);
}

/* Files that run with the rights of the system: an app that could write them
 * would have those rights. */
static bool runs(const char *path)
{
    static const char *const ext[] = { ".py", ".mpy", ".sh", ".elf", ".czu", ".img",
                                       ".js", ".mjs", ".cjs", ".jsx", ".ts", ".tsx", ".app" };
    size_t n = strlen(path);
    for (size_t i = 0; i < CZ_ARRAY_SIZE(ext); i++)
        if (n > strlen(ext[i]) && !strcasecmp(path + n - strlen(ext[i]), ext[i]))
            return true;
    return false;
}

int policy_path(const char *id, u32 perms, const char *path, bool write, char out[CZ_PATH_MAX])
{
    char own[64];
    if (!policy_id_ok(id))
        return -CZ_EPERM;
    data_dir(id, own);
    int r = cz_path_join(out, CZ_PATH_MAX, own, path);
    if (r < 0)
        return r;
    int depth = 0;
    for (const char *p = out; *p == '/' && p[1];) {
        size_t n = strcspn(++p, "/");
        if (!name_ok(p, n))
            return -CZ_EINVAL;
        p += n;
        depth++;
    }
    if (inside(out, own))
        return write && !strcasecmp(out, own) ? -CZ_EPERM : 0;       /* not the folder itself */
    if (!(perms & (write ? CZ_PERM_FILES : CZ_PERM_FILES | CZ_PERM_FILES_READ)))
        return -CZ_EPERM;
    if (inside(out, "/tmp"))
        return write && depth < 2 ? -CZ_EPERM : 0;
    if (inside(out, "/sd/system") || inside(out, CZ_ELF_APP_DIR))
        return -CZ_EPERM;                              /* passwords and keys; other apps */
    if (!write)
        return depth == 0 || inside(out, "/sd") ? 0 : -CZ_EPERM;
    /* what the device boots from: the card's top folder, firmware, updates */
    if (!inside(out, "/sd") || depth < 3 || inside(out, "/sd/firmware") || inside(out, "/sd/overlays") ||
        inside(out, "/sd/update") || inside(out, "/sd/lib") || runs(out))
        return -CZ_EPERM;
    return 0;
}

int policy_setting(const char *id, const char *key, bool write, char *out, size_t n)
{
    static const char *const pub[] = { "time.tz_offset_min", "time.24h", "time.seconds", "ui.theme", "ui.accent" };
    if (!policy_id_ok(id) || !key[0])
        return -CZ_EINVAL;
    for (const char *p = key; *p; p++)
        if ((u8)*p <= ' ' || *p == '=' || *p == '/' || (u8)*p >= 0x7f)
            return -CZ_EINVAL;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(pub); i++)
        if (!strcmp(key, pub[i])) {
            if (write)
                return -CZ_EPERM;
            return strlcpy(out, key, n) < n ? 0 : -CZ_EINVAL;
        }
    return (size_t)snprintf(out, n, "app.%s/%s", id, key) < n ? 0 : -CZ_EINVAL;    /* its own */
}
