/* Photos: BMP files and their names (owner: drivers/camera).  Only the VFS is
 * used: also part of libcz (lib/libcz). */
#include <cz/camera.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <string.h>
#include <stdio.h>

static void le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void le16w(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

int cz_camera_save_bmp(const char *path, const cz_camera_frame_t *f)
{
    if (!path || !f || !f->data || !f->width || !f->height)
        return -CZ_EINVAL;
    u32 row = ((u32)f->width * 3 + 3) & ~3u;
    u32 img = row * f->height;
    u8 h[54] = { 'B', 'M' };
    le32(h + 2, 54 + img);
    le32(h + 10, 54);
    le32(h + 14, 40);
    le32(h + 18, f->width);
    le32(h + 22, f->height);                 /* positive: bottom-up */
    le16w(h + 26, 1);
    le16w(h + 28, 24);
    le32(h + 34, img);
    le32(h + 38, 2835);                      /* 72 dpi */
    le32(h + 42, 2835);
    u8 *line = cz_malloc(row);
    if (!line)
        return -CZ_ENOMEM;
    cz_file_t *fp;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &fp);
    if (r < 0) {
        cz_free(line);
        return r;
    }
    if (cz_write(fp, h, sizeof(h)) != (ssize_t)sizeof(h))
        r = -CZ_EIO;
    for (int y = f->height - 1; y >= 0 && r == 0; y--) {
        const u8 *src = (const u8 *)f->data + (size_t)y * f->stride;
        memset(line, 0, row);
        for (u32 x = 0; x < f->width; x++) {
            u8 rr, gg, bb;
            if (f->format == CZ_CAM_GRAY8) {
                rr = gg = bb = src[x];
            } else {
                u16 c = ((const u16 *)src)[x];
                rr = (u8)(((c >> 11) & 31) * 255 / 31);
                gg = (u8)(((c >> 5) & 63) * 255 / 63);
                bb = (u8)((c & 31) * 255 / 31);
            }
            line[x * 3] = bb;
            line[x * 3 + 1] = gg;
            line[x * 3 + 2] = rr;
        }
        if (cz_write(fp, line, row) != (ssize_t)row)
            r = -CZ_EIO;
    }
    int rc = cz_close(fp);
    if (r == 0 && rc < 0)
        r = rc;
    cz_free(line);
    if (r < 0)
        cz_unlink(path);
    return r;
}

int cz_camera_photo_path(char *out, size_t len)
{
    int r = cz_mkdir_p("/sd/DCIM");
    if (r < 0 && r != -CZ_EEXIST)
        return r;
    for (int n = 1; n <= 9999; n++) {
        snprintf(out, len, "/sd/DCIM/IMG_%04d.bmp", n);
        cz_stat_t st;
        if (cz_stat(out, &st) < 0)
            return 0;
    }
    return -CZ_ENOSPC;
}
