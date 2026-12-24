/* Cover art of a track (cz_player_cover): the picture embedded in the file
 * (lib/codecs cz_decoder_cover), else an image in the track's folder.
 *
 * Folder images, best first: cover, folder, front, album, albumart (any of
 * .jpg .jpeg .png .bmp .gif, any case), AlbumArt_{...}_Large.jpg (Windows
 * Media Player), a name containing "cover" or "front", AlbumArtSmall, then
 * any other picture.  The choice for the last folder is remembered for a
 * minute, so the tracks of an album do not each list the folder.          */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/music_codec.h>
#include <cz/music_player.h>

#define DIR_CACHE_MS 60000

static struct {
    char dir[256];
    char file[256];          /* "" = the folder has no picture */
    u64  when;
} dc;

static bool is_image(const char *name)
{
    const char *d = strrchr(name, '.');
    return d && (!strcasecmp(d, ".jpg") || !strcasecmp(d, ".jpeg") || !strcasecmp(d, ".png") ||
                 !strcasecmp(d, ".bmp") || !strcasecmp(d, ".gif"));
}

static bool contains_ci(const char *s, size_t n, const char *w)
{
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++)
        if (!strncasecmp(s + i, w, wl))
            return true;
    return false;
}

/* Lower is better; 100 = not a picture. */
static int rank(const char *name)
{
    if (name[0] == '.' || !is_image(name))
        return 100;
    size_t n = (size_t)(strrchr(name, '.') - name);
    static const char *const best[] = { "cover", "folder", "front", "album", "albumart" };
    for (int i = 0; i < 5; i++)
        if (n == strlen(best[i]) && !strncasecmp(name, best[i], n))
            return i;
    if (!strncasecmp(name, "AlbumArt_", 9) && contains_ci(name, n, "_Large"))
        return 10;
    if (contains_ci(name, n, "cover") || contains_ci(name, n, "front"))
        return 11;
    if (!strncasecmp(name, "AlbumArtSmall", 13))
        return 20;
    if (contains_ci(name, n, "back") || contains_ci(name, n, "cd") || contains_ci(name, n, "disc"))
        return 40;
    return 30;
}

static void folder_pick(const char *dir, char *out, size_t n)
{
    out[0] = 0;
    cz_dir_t *d;
    if (cz_opendir(dir, &d) < 0)
        return;
    cz_dirent_t de;
    int best = 100, seen = 0;
    char name[256] = "";
    while (cz_readdir(d, &de) > 0) {
        if (de.is_dir)
            continue;
        int r = rank(de.name);
        if (r < best || (r == best && r < 100 && cz_player_namecmp(de.name, name) < 0)) {
            best = r;
            strlcpy(name, de.name, sizeof(name));
        }
        if ((++seen & 63) == 0)
            cz_yield();
    }
    cz_closedir(d);
    if (best < 100)
        snprintf(out, n, "%s/%s", dir, name);
}

int cz_player_cover(const char *track, void **data, size_t *len, char *src, size_t srclen)
{
    if (!track || !data || !len)
        return -CZ_EINVAL;
    *data = NULL;
    *len = 0;
    if (src && srclen)
        src[0] = 0;
    if (cz_decoder_cover(track, data, len) == 0) {
        if (src && srclen)
            snprintf(src, srclen, "embedded");
        return 0;
    }
    char dir[256];
    strlcpy(dir, track, sizeof(dir));
    char *sl = strrchr(dir, '/');
    if (!sl)
        return -CZ_ENOENT;
    *(sl == dir ? sl + 1 : sl) = 0;
    u64 now = cz_time_ms();
    if (strcmp(dc.dir, dir) || now - dc.when > DIR_CACHE_MS) {
        folder_pick(dir, dc.file, sizeof(dc.file));
        strlcpy(dc.dir, dir, sizeof(dc.dir));
        dc.when = now;
    }
    if (!dc.file[0])
        return -CZ_ENOENT;
    cz_stat_t st;
    if (cz_stat(dc.file, &st) < 0 || st.size > (16u << 20)) {
        dc.when = 0;                     /* gone or huge: look again next time */
        return -CZ_ENOENT;
    }
    char *buf = NULL;
    int r = cz_read_file(dc.file, &buf, len);
    if (r < 0)
        return r;
    *data = buf;
    if (src && srclen)
        snprintf(src, srclen, "%s", dc.file);
    return 0;
}
