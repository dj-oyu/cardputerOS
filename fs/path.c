/* Path arithmetic (owner: fs).  No I/O: also part of libcz (lib/libcz) and of
 * the host tests. */
#include <cz/vfs.h>
#include <string.h>

/* ---------------------------------------------------------------- paths */
static int push_path(char *out, size_t outlen, size_t *len, const char *s)
{
    while (*s) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        const char *e = s;
        while (*e && *e != '/')
            e++;
        size_t n = (size_t)(e - s);
        if (n == 1 && s[0] == '.') {
            /* stay */
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (*len > 0 && out[*len - 1] != '/')
                (*len)--;
            if (*len > 0)
                (*len)--;
        } else {
            if (*len + 1 + n + 1 > outlen)
                return -CZ_EINVAL;
            out[(*len)++] = '/';
            memcpy(out + *len, s, n);
            *len += n;
        }
        s = e;
    }
    return 0;
}

int cz_path_join(char *out, size_t outlen, const char *cwd, const char *path)
{
    char tmp[CZ_PATH_MAX];
    size_t len = 0;
    if (!out || outlen < 2)
        return -CZ_EINVAL;
    if (!path)
        path = "";
    if (path[0] != '/' && cwd) {
        int r = push_path(tmp, sizeof(tmp), &len, cwd);
        if (r)
            return r;
    }
    int r = push_path(tmp, sizeof(tmp), &len, path);
    if (r)
        return r;
    if (len == 0)
        tmp[len++] = '/';
    if (len + 1 > outlen)
        return -CZ_EINVAL;
    memcpy(out, tmp, len);
    out[len] = 0;
    return 0;
}
