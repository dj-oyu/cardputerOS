/* Host unit test for fs/: path normalisation, RAM fs, FatFs backend on a
 * file-backed SD image (from mkimg.sh), settings store and f_mkfs on a RAM
 * disk.  run.sh verifies the written images afterwards with mtools and
 * fsck_msdos (independent FAT implementations).
 *   test_fs SD_IMAGE RAMDISK_OUT                                           */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/fs_settings.h>
#include "fs_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKEQ(expr, want) do { long long __v = (long long)(expr), __w = (long long)(want); \
    checks++; if (__v != __w) { fails++; \
    printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #expr, __v, __w); } } while (0)

static bool file_is(const char *path, const char *want)
{
    char *d = NULL;
    size_t n = 0;
    int r = cz_read_file(path, &d, &n);
    bool ok = r == 0 && n == strlen(want) && memcmp(d, want, n) == 0;
    if (!ok)
        printf("  %s: r=%d len=%zu '%s'\n", path, r, n, d ? d : "");
    cz_free(d);
    return ok;
}

static bool dir_has(const char *dir, const char *name, bool is_dir)
{
    cz_dir_t *d;
    cz_dirent_t e;
    bool found = false;
    if (cz_opendir(dir, &d))
        return false;
    while (cz_readdir(d, &e) == 1)
        if (strcmp(e.name, name) == 0 && e.is_dir == is_dir)
            found = true;
    cz_closedir(d);
    return found;
}

static void test_paths(void)
{
    static const struct { const char *cwd, *path, *want; } v[] = {
        { "/", "a/b", "/a/b" }, { "/sd", "..", "/" }, { "/sd/music", "../tmp/./x", "/sd/tmp/x" },
        { "/x", "/abs//path/", "/abs/path" }, { NULL, "rel", "/rel" }, { "/", "../../..", "/" },
        { "/a/b", "", "/a/b" }, { "/a/b", ".", "/a/b" }, { "/", "a/../b/./c/..", "/b" },
        { "/sd", "日本語/./ファイル", "/sd/日本語/ファイル" }, { "//sd//", "x//", "/sd/x" },
        { "/sd", "...", "/sd/..." }, { "/", "/", "/" },
    };
    char b[64];
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(v); i++) {
        int r = cz_path_join(b, sizeof(b), v[i].cwd, v[i].path);
        CHECK(r == 0 && strcmp(b, v[i].want) == 0);
    }
    CHECKEQ(cz_path_join(b, 4, "/", "abcdef"), -CZ_EINVAL);
    CHECKEQ(cz_path_join(b, 2, "/", ""), 0);
    strcpy(b, "/sd/music");
    CHECK(cz_path_join(b, sizeof(b), b, "../x") == 0 && strcmp(b, "/sd/x") == 0);
}

static void test_basic(const char *root)
{
    char base[64], p[160], q[160], buf[64];
    cz_file_t *f;
    cz_stat_t st;
    snprintf(base, sizeof(base), "%s/basic", root);
    CHECKEQ(cz_mkdir(base), 0);
    snprintf(p, sizeof(p), "%s/a.txt", base);
    CHECKEQ(cz_write_file(p, "hello", 5), 0);
    CHECKEQ(cz_open(p, CZ_O_WRONLY | CZ_O_APPEND, &f), 0);
    CHECKEQ(cz_write(f, " world", 6), 6);
    CHECKEQ(cz_close(f), 0);
    CHECK(file_is(p, "hello world"));
    CHECKEQ(cz_open(p, CZ_O_RDWR, &f), 0);
    CHECKEQ(cz_seek(f, -5, CZ_SEEK_END), 6);
    CHECKEQ(cz_write(f, "W", 1), 1);
    CHECKEQ(cz_seek(f, 0, CZ_SEEK_SET), 0);
    memset(buf, 0, sizeof(buf));
    CHECKEQ(cz_read(f, buf, sizeof(buf)), 11);
    CHECK(strcmp(buf, "hello World") == 0);
    CHECKEQ(cz_ftruncate(f, 5), 0);
    CHECKEQ(cz_close(f), 0);
    CHECK(file_is(p, "hello"));
    CHECKEQ(cz_open(p, CZ_O_RDWR | CZ_O_CREAT | CZ_O_EXCL, &f), -CZ_EEXIST);
    CHECKEQ(cz_open(base, CZ_O_RDONLY, &f), -CZ_EISDIR);
    snprintf(q, sizeof(q), "%s/b.txt", base);
    CHECKEQ(cz_rename(p, q), 0);
    CHECKEQ(cz_stat(p, &st), -CZ_ENOENT);
    CHECKEQ(cz_stat(q, &st), 0);
    CHECK(!st.is_dir && st.size == 5);
    snprintf(p, sizeof(p), "%s/d1/d2", base);
    CHECKEQ(cz_mkdir_p(p), 0);
    snprintf(p, sizeof(p), "%s/d1", base);
    CHECKEQ(cz_unlink(p), -CZ_EBUSY);
    snprintf(p, sizeof(p), "%s/d1/d2", base);
    CHECKEQ(cz_unlink(p), 0);
    snprintf(p, sizeof(p), "%s/d1", base);
    CHECKEQ(cz_unlink(p), 0);
    snprintf(p, sizeof(p), "%s/ファイル 名前.txt", base);
    CHECKEQ(cz_write_file(p, "x", 1), 0);
    CHECK(dir_has(base, "ファイル 名前.txt", false));
    CHECKEQ(cz_unlink(p), 0);
    CHECKEQ(cz_unlink(q), 0);
    CHECKEQ(cz_unlink(base), 0);
    CHECKEQ(cz_stat(base, &st), -CZ_ENOENT);
}

/* ---------------------------------------------------------------- block devices */
typedef struct { cz_blockdev_t dev; int fd; u64 off; u8 *mem; u64 reads; u32 largest_read; } hblk_t;

static int hb_read(cz_blockdev_t *d, u64 lba, u32 n, void *buf)
{
    hblk_t *h = d->priv;
    h->reads += n;
    if (n > h->largest_read) h->largest_read = n;
    if (lba + n > d->num_blocks)
        return -CZ_EINVAL;
    if (h->mem) {
        memcpy(buf, h->mem + lba * 512, (size_t)n * 512);
        return 0;
    }
    return pread(h->fd, buf, (size_t)n * 512, (off_t)(h->off + lba * 512)) == (ssize_t)n * 512 ? 0 : -CZ_EIO;
}

static int hb_write(cz_blockdev_t *d, u64 lba, u32 n, const void *buf)
{
    hblk_t *h = d->priv;
    if (lba + n > d->num_blocks)
        return -CZ_EINVAL;
    if (h->mem) {
        memcpy(h->mem + lba * 512, buf, (size_t)n * 512);
        return 0;
    }
    return pwrite(h->fd, buf, (size_t)n * 512, (off_t)(h->off + lba * 512)) == (ssize_t)n * 512 ? 0 : -CZ_EIO;
}

static int hb_sync(cz_blockdev_t *d) { hblk_t *h = d->priv; return h->mem ? 0 : (fsync(h->fd) ? -CZ_EIO : 0); }

static void test_sd_image(const char *img)
{
    static hblk_t sd;
    sd.fd = open(img, O_RDWR);
    CHECK(sd.fd >= 0);
    if (sd.fd < 0)
        return;
    u8 mbr[512];
    CHECK(pread(sd.fd, mbr, 512, 0) == 512 && mbr[510] == 0x55 && mbr[511] == 0xAA);
    u32 start = mbr[454] | mbr[455] << 8 | mbr[456] << 16 | (u32)mbr[457] << 24;
    u32 count = mbr[458] | mbr[459] << 8 | mbr[460] << 16 | (u32)mbr[461] << 24;
    sd.off = (u64)start * 512;
    sd.dev = (cz_blockdev_t){ .name = "sd0p1", .block_size = 512, .num_blocks = count,
                              .read = hb_read, .write = hb_write, .sync = hb_sync, .priv = &sd };
    CHECKEQ(cz_blockdev_register(&sd.dev), 0);
    CHECKEQ(cz_mount("/sd", "sd0p1"), 0);
    CHECKEQ(cz_mount("/sd", "sd0p1"), -CZ_EBUSY);

    /* fixture */
    CHECK(file_is("/sd/hello.txt", "Hello from the SD card!\n"));
    CHECK(file_is("/sd/dir/sub/deep.txt", "deep\n"));
    CHECK(file_is("/sd/日本語のファイル名.txt", "こんにちは世界\n"));
    CHECK(dir_has("/sd", "A rather long file name with spaces.text", false));
    CHECK(dir_has("/", "sd", true) && dir_has("/", "tmp", true));
    cz_mount_info_t mi;
    CHECKEQ(cz_mount_get(1, &mi), 0);
    CHECK(!strcmp(mi.mountpoint, "/sd") && !strcmp(mi.fstype, "fat32") && !strcmp(mi.label, "CZTEST"));
    u64 total, freeb;
    CHECKEQ(cz_statfs("/sd/dir", &total, &freeb), 0);
    cz_fsinfo_t info;
    CHECKEQ(cz_fsinfo("/sd/dir", &info), 0);
    CHECK(info.type == 0x4d44 && info.block_size >= 512 && !(info.block_size % 512));
    CHECK(info.total_bytes == total && info.free_bytes == freeb && !(freeb % info.block_size));
    CHECKEQ(cz_fsinfo("/sd/dir/no-such-entry", &info), -CZ_ENOENT);
    CHECK(total > 60u << 20 && freeb > 50u << 20 && freeb < total);

    test_basic("/sd");

    /* files left behind for the mtools / fsck checks in run.sh */
    CHECKEQ(cz_mkdir_p("/sd/hosttest/sub/deep"), 0);
    CHECKEQ(cz_write_file("/sd/hosttest/日本語テキスト.txt", "UTF-8 ✓ テスト\n", strlen("UTF-8 ✓ テスト\n")), 0);
    CHECKEQ(cz_write_file("/sd/hosttest/A long name with spaces.text", "spaces\n", 7), 0);
    CHECKEQ(cz_write_file("/sd/hosttest/before.txt", "renamed\n", 8), 0);
    CHECKEQ(cz_rename("/sd/hosttest/before.txt", "/sd/hosttest/renamed.txt"), 0);
    CHECKEQ(cz_write_file("/sd/hosttest/deleted.txt", "gone\n", 5), 0);
    CHECKEQ(cz_unlink("/sd/hosttest/deleted.txt"), 0);
    u8 *big = malloc(200000);
    for (u32 i = 0; i < 200000; i++)
        big[i] = (u8)((i * 7 + i / 512) & 255);
    cz_file_t *f;
    CHECKEQ(cz_open("/sd/hosttest/sub/deep/file.bin", CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f), 0);
    for (u32 off = 0; off < 200000; off += 7000)
        CHECKEQ(cz_write(f, big + off, off + 7000 > 200000 ? 200000 - off : 7000),
                off + 7000 > 200000 ? 200000 - off : 7000);
    CHECKEQ(cz_close(f), 0);
    /* Split a file with an allocated gap. Cross the gap, the transfer cap,
       an unaligned head and a partial final sector on the same handle. */
    const char *split = "/sd/hosttest/split.bin";
    const char *gap = "/sd/hosttest/gap.bin";
    CHECKEQ(cz_write_file(split, big, 32768), 0);
    CHECKEQ(cz_write_file(gap, big, 8192), 0);
    CHECKEQ(cz_open(split, CZ_O_WRONLY | CZ_O_APPEND, &f), 0);
    CHECKEQ(cz_write(f, big + 32768, 200000-32768), 200000-32768);
    CHECKEQ(cz_close(f), 0);
    CHECKEQ(cz_open(split, CZ_O_RDONLY, &f), 0);
    u8 *copy = malloc(200001);
    sd.largest_read = 0;
    CHECKEQ(cz_read(f, copy, 70003), 70003);
    CHECKEQ(cz_read(f, copy + 70003, 129998), 129997);
    CHECKEQ(cz_read(f, copy, 1), 0);
    CHECK(!memcmp(copy, big, 200000));
    CHECK(sd.largest_read > info.block_size / 512 && sd.largest_read <= 128);
    CHECKEQ(cz_seek(f, 512, CZ_SEEK_SET), 512);
    CHECKEQ(cz_read(f, copy, 131072), 131072);
    CHECKEQ(cz_read(f, copy + 131072, 517), 517);
    CHECK(!memcmp(copy, big + 512, 131072 + 517));
    CHECKEQ(cz_close(f), 0);
    free(copy);
    CHECKEQ(cz_unlink(split), 0);
    CHECKEQ(cz_unlink(gap), 0);
    /* Include FAT metadata reads, but reject a full copy before shrinking. */
    const char *shrink = "/sd/hosttest/shrink.bin";
    CHECKEQ(cz_write_file(shrink, big, 200000), 0);
    u64 before = sd.reads;
    CHECKEQ(cz_truncate_file(shrink, 3, NULL), 0);
    printf("truncate 200000 -> 3: %llu sectors read\n", (unsigned long long)(sd.reads - before));
    CHECK((sd.reads - before) * 512 < 200000);
    CHECKEQ(cz_open(shrink, CZ_O_RDONLY, &f), 0);
    u8 prefix[4];
    CHECKEQ(cz_read(f, prefix, sizeof(prefix)), 3);
    CHECK(!memcmp(prefix, big, 3));
    CHECKEQ(cz_close(f), 0);
    CHECKEQ(cz_unlink(shrink), 0);
    free(big);
    u64 freeb2;
    CHECKEQ(cz_statfs("/sd", &total, &freeb2), 0);
    CHECK(freeb2 < freeb);

    /* settings */
    CHECKEQ(cz__settings_load(), 0);
    CHECKEQ(cz_setting_get_int("display.brightness", 0), 42);
    CHECKEQ(cz_setting_get_int("ssh.enabled", 0), 1);
    CHECK(!strcmp(cz_setting_get("bt.name", ""), "Cardputer Test"));
    CHECK(!cz_settings_dirty());
    CHECKEQ(cz_setting_set("host.test", "hello world"), 0);
    CHECKEQ(cz_setting_set_int("host.count", 7), 0);
    CHECKEQ(cz_setting_set_int("display.brightness", 43), 0);
    CHECKEQ(cz_setting_set(" lead", "x"), -CZ_EINVAL);
    CHECKEQ(cz_setting_set("a=b", "x"), -CZ_EINVAL);
    CHECKEQ(cz_setting_set("wifi.net.My Home.psk", "pass word"), 0);
    CHECK(cz_settings_dirty());
    CHECKEQ(cz__settings_load(), 0);               /* RAM changes win over the file */
    CHECKEQ(cz_setting_get_int("display.brightness", 0), 43);
    CHECKEQ(cz_settings_save(), 0);
    CHECK(!cz_settings_dirty());
    const char *k, *v;
    int n = 0;
    while (cz_setting_at(n, &k, &v))
        n++;
    CHECKEQ(n, 6);

    /* cz_vfs_sync_all: the directory entry is updated while the file stays open */
    cz_stat_t st;
    CHECKEQ(cz_open("/sd/hosttest/synced.txt", CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f), 0);
    CHECKEQ(cz_write(f, "synced\n", 7), 7);
    CHECKEQ(cz_stat("/sd/hosttest/synced.txt", &st), 0);
    CHECKEQ(st.size, 0);
    CHECKEQ(cz_vfs_sync_all(), 0);
    CHECKEQ(cz_stat("/sd/hosttest/synced.txt", &st), 0);
    CHECKEQ(st.size, 7);
    CHECKEQ(cz_close(f), 0);

    CHECKEQ(cz_open("/sd/hello.txt", CZ_O_RDONLY, &f), 0);
    CHECKEQ(cz_umount("/sd"), -CZ_EBUSY);
    cz_close(f);
    CHECKEQ(cz_umount("/sd"), 0);
    CHECK(!cz_is_mounted("/sd"));
    CHECKEQ(cz_settings_save(), -CZ_ENODEV);
    close(sd.fd);
}

static void test_ramdisk(const char *out)
{
    static hblk_t rd;
    const size_t sz = 16u << 20;
    rd.mem = calloc(1, sz);
    rd.dev = (cz_blockdev_t){ .name = "ram0", .block_size = 512, .num_blocks = sz / 512,
                              .read = hb_read, .write = hb_write, .sync = hb_sync, .priv = &rd };
    CHECKEQ(cz_blockdev_register(&rd.dev), 0);
    CHECKEQ(cz_mount("/ram", "ram0"), -CZ_ENODEV);   /* not formatted yet */
    CHECKEQ(cz_format("ram0", "HOSTRAM"), 0);
    CHECKEQ(cz_mount("/ram", "ram0"), 0);
    CHECKEQ(cz_format("ram0", NULL), -CZ_EBUSY);
    test_basic("/ram");
    CHECKEQ(cz_write_file("/ram/hello.txt", "ramdisk\n", 8), 0);
    CHECKEQ(cz_mkdir("/ram/日本"), 0);
    CHECKEQ(cz_write_file("/ram/日本/語.txt", "jp\n", 3), 0);
    CHECKEQ(cz_umount("/ram"), 0);
    FILE *fp = fopen(out, "wb");
    CHECK(fp != NULL);
    if (fp) {
        fwrite(rd.mem, 1, sz, fp);
        fclose(fp);
    }
}

int main(int argc, char **argv)
{
    extern int shim_verbose;
    shim_verbose = getenv("V") != NULL;
    test_paths();
    CHECKEQ(cz__ramfs_mount("/tmp", 1 << 20), 0);
    test_basic("/tmp");
    /* RAM fs limits */
    cz_file_t *f;
    CHECKEQ(cz_open("/tmp/big", CZ_O_WRONLY | CZ_O_CREAT, &f), 0);
    static u8 chunk[300000];
    CHECKEQ(cz_write(f, chunk, sizeof(chunk)), sizeof(chunk));
    CHECKEQ(cz_write(f, chunk, sizeof(chunk)), sizeof(chunk));
    CHECKEQ(cz_write(f, chunk, sizeof(chunk)), sizeof(chunk));
    CHECKEQ(cz_write(f, chunk, sizeof(chunk)), -CZ_ENOSPC);
    CHECKEQ(cz_unlink("/tmp/big"), 0);                 /* unlink while open */
    CHECKEQ(cz_fsize(f), 900000);
    cz_stat_t held;
    CHECKEQ(cz_fstat(f, &held), 0);
    CHECKEQ(held.size, 900000);
    CHECK(!held.is_dir);
    CHECKEQ(cz_close(f), 0);
    u64 t, fr;
    CHECKEQ(cz_statfs("/tmp", &t, &fr), 0);
    cz_fsinfo_t info;
    CHECKEQ(cz_fsinfo("/tmp", &info), 0);
    CHECK(info.type == 0x858458f6u && info.block_size == 1 && info.free_bytes == fr);
    CHECKEQ(cz_fsinfo("/tmp/missing", &info), -CZ_ENOENT);
    CHECK(t == 1 << 20 && fr == t);
    if (argc > 1)
        test_sd_image(argv[1]);
    if (argc > 2)
        test_ramdisk(argv[2]);
    printf("host fs test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
