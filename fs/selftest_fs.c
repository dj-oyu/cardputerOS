/* Storage self test (build with -D CZ_SELFTEST_FS).  Expects the fixture
 * image from tests/host/storage/mkimg.sh; prints "FS SELFTEST PASS/FAIL".
 * Driven by tests/host/storage/qemu_test.sh (two boots, then mtools checks).
 * (owner: fs/)                                                              */
#ifdef CZ_SELFTEST_FS
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/fs_sd.h>
#include <cz/fs_settings.h>
#include <string.h>
#include <stdio.h>

#define T "fstest"
static int checks, fails;

#define CHECK(c) do { checks++; if (!(c)) { fails++; \
    CZ_LOGE(T, "FAIL %s:%d: %s", __FILE__, __LINE__, #c); } } while (0)
#define CHECKEQ(expr, want) do { long long __v = (long long)(expr), __w = (long long)(want); \
    checks++; if (__v != __w) { fails++; \
    CZ_LOGE(T, "FAIL %s:%d: %s = %lld, want %lld", __FILE__, __LINE__, #expr, __v, __w); } } while (0)

static bool file_is(const char *path, const char *want)
{
    char *d = NULL;
    size_t n = 0;
    int r = cz_read_file(path, &d, &n);
    bool ok = r == 0 && n == strlen(want) && memcmp(d, want, n) == 0;
    if (!ok)
        CZ_LOGE(T, "%s: r=%d len=%u content '%s'", path, r, (unsigned)n, d ? d : "");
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

static int rm_rf(const char *path)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r)
        return r == -CZ_ENOENT ? 0 : r;
    if (st.is_dir) {
        for (;;) {                       /* delete one entry per directory scan */
            cz_dir_t *d;
            cz_dirent_t e;
            if (cz_opendir(path, &d))
                break;
            int got = cz_readdir(d, &e);
            cz_closedir(d);
            if (got != 1)
                break;
            char *sub = cz_malloc(CZ_PATH_MAX);
            if (!sub || cz_path_join(sub, CZ_PATH_MAX, path, e.name)) {
                cz_free(sub);
                return -CZ_ENOMEM;
            }
            r = rm_rf(sub);
            cz_free(sub);
            if (r)
                return r;
        }
    }
    return cz_unlink(path);
}

/* ---------------------------------------------------------------- paths */
static void test_paths(void)
{
    static const struct { const char *cwd, *path, *want; } v[] = {
        { "/", "a/b", "/a/b" },
        { "/sd", "..", "/" },
        { "/sd/music", "../tmp/./x", "/sd/tmp/x" },
        { "/x", "/abs//path/", "/abs/path" },
        { NULL, "rel", "/rel" },
        { "/", "../../..", "/" },
        { "/a/b", "", "/a/b" },
        { "/a/b", ".", "/a/b" },
        { "/", "a/../b/./c/..", "/b" },
        { "/sd", "日本語/./ファイル", "/sd/日本語/ファイル" },
        { "//sd//", "x//", "/sd/x" },
    };
    char b[64];
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(v); i++) {
        int r = cz_path_join(b, sizeof(b), v[i].cwd, v[i].path);
        CHECK(r == 0 && strcmp(b, v[i].want) == 0);
        if (r || strcmp(b, v[i].want))
            CZ_LOGE(T, "path_join(%s, %s) = %d '%s'", v[i].cwd ? v[i].cwd : "NULL", v[i].path, r, b);
    }
    CHECKEQ(cz_path_join(b, 4, "/", "abcdef"), -CZ_EINVAL);
    strcpy(b, "/sd/music");
    CHECK(cz_path_join(b, sizeof(b), b, "../x") == 0 && strcmp(b, "/sd/x") == 0);   /* aliasing */
}

/* ---------------------------------------------------------------- generic fs ops */
typedef struct {
    const char *path;
    volatile bool cancel;
    cz_sem_t done;
    bool intact;
} publish_probe_t;

static void cancel_and_read(void *arg)
{
    publish_probe_t *probe = arg;
    probe->cancel = true;
    probe->intact = file_is(probe->path, "old");
    cz_sem_post(&probe->done);
}

static void test_stream(const char *root, const char *path)
{
    cz_stage_t *first, *second;
    CHECKEQ(cz_write_file(path, "old", 3), 0);
    int rc = cz_stage_begin(path, &first);
    CHECKEQ(rc, 0);
    if (rc) return;
    CHECKEQ(cz_stage_write(first, "new", 3), 0);
    CHECK(file_is(path, "old"));
    CHECK(!dir_has(root, "CZS00000.TMP", false));
    char stage[64];
    snprintf(stage, sizeof(stage), "%s/CZS00000.TMP", root);
    cz_file_t *f;
    CHECKEQ(cz_open(stage, CZ_O_RDONLY, &f), -CZ_EBUSY);
    CHECKEQ(cz_unlink(stage), -CZ_EBUSY);
    CHECKEQ(cz_rename(path, stage), -CZ_EBUSY);
    rc = cz_stage_begin(path, &second);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_write(second, "bad", 3), 0);
        CHECKEQ(cz_stage_finish(second, false, NULL), 0);
    }
    CHECKEQ(cz_stage_write_at(first, "N", 1, 0, NULL), 0);
    CHECKEQ(cz_stage_write(first, "!", 1), 0);
    CHECKEQ(cz_stage_finish(first, true, NULL), 0);
    CHECK(file_is(path, "New!"));
    rc = cz_stage_begin(path, &second);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_write(second, "+", 1), 0);
        CHECKEQ(cz_publish_file(path, "?", 1, true, NULL), 0);
        CHECKEQ(cz_stage_append(second, NULL), 0);
        CHECK(file_is(path, "New!?+"));
    }
    volatile bool cancel = true;
    CHECKEQ(cz_stage_update(path, &first, &cancel), -CZ_ECANCELED);
    CHECK(first == NULL);
    rc = cz_stage_update(path, &first, NULL);
    CHECKEQ(rc, 0);
    if (!rc) {
        char initial = 0;
        CHECKEQ(cz_read(cz_stage_view(first), &initial, 1), 1);
        CHECKEQ(initial, 'N');
        CHECKEQ(cz_stage_write(first, "ow", 2), 0);
        CHECK(file_is(path, "New!?+"));
        CHECKEQ(cz_stage_finish(first, true, NULL), 0);
        CHECK(file_is(path, "Now!?+"));
    }
    int ap = CZ_O_CREAT | CZ_O_APPEND | CZ_O_RDWR;
    CHECKEQ(cz_stage_open(path, &first, ap | CZ_O_EXCL, NULL), -CZ_EEXIST);
    rc = cz_stage_open(path, &first, ap, NULL);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_write_at(first, "A", 1, 0, NULL), 0);
        CHECKEQ(cz_tell(cz_stage_view(first)), 0);
        CHECKEQ(cz_publish_file(path, "B", 1, true, NULL), 0);
        CHECKEQ(cz_stage_append(first, NULL), 0);
        CHECK(file_is(path, "Now!?+BA"));
    }
    rc = cz_stage_open(path, &first, CZ_O_WRONLY | CZ_O_APPEND | CZ_O_CREAT, NULL);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_write(first, "CD", 2), 0);
        cz_stat_t staged_info;
        CHECKEQ(cz_stage_stat(first, &staged_info), 0);
        CHECKEQ(staged_info.size, 10);
        CHECKEQ(cz_stage_truncate(&first, 9, NULL), 0);
        CHECKEQ(cz_stage_write(first, "!", 1), 0);
        CHECKEQ(cz_stage_append(first, NULL), 0);
        CHECK(file_is(path, "Now!?+BAC!"));
    }
    rc = cz_stage_update(path, &first, NULL);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_truncate(&first, 2, NULL), 0);
        CHECKEQ(cz_stage_truncate(&first, 10, NULL), 0);
        char bytes[10];
        CHECKEQ(cz_read(cz_stage_view(first), bytes, sizeof(bytes)), 10);
        CHECK(!memcmp(bytes, "No\0\0\0\0\0\0\0\0", 10));
        CHECKEQ(cz_stage_finish(first, false, NULL), 0);
        CHECK(file_is(path, "Now!?+BAC!"));
    }
    CHECKEQ(cz_truncate_file(path, 3, &cancel), -CZ_ECANCELED);
    CHECK(file_is(path, "Now!?+BAC!"));
    CHECKEQ(cz_truncate_file(path, 3, NULL), 0);
    CHECK(file_is(path, "Now"));
    CHECKEQ(cz_unlink(path), 0);
    CHECKEQ(cz_truncate_file(path, 0, NULL), -CZ_ENOENT);
    CHECKEQ(cz_stage_update(path, &first, NULL), -CZ_ENOENT);
    rc = cz_stage_open(path, &first, ap | CZ_O_EXCL, NULL);
    CHECKEQ(rc, 0);
    if (!rc) {
        CHECKEQ(cz_stage_open(path, &second, ap | CZ_O_EXCL, NULL), -CZ_EEXIST);
        CHECKEQ(cz_write_file(path, "late", 4), 0);
        CHECKEQ(cz_stage_append(first, NULL), -CZ_EEXIST);
        CHECK(file_is(path, "late"));
        CHECKEQ(cz_unlink(path), 0);
    }
    CHECK(!dir_has(root, "CZS00000.TMP", false));
}

static void test_publish(const char *path, const char *src)
{
    CHECKEQ(cz_publish_file(path, "old", 3, false, NULL), 0);
    publish_probe_t probe = {.path = path};
    cz_sem_init(&probe.done, 0);
    static const char data[32768] = {1};
    if (cz_thread_create("fs-cancel", cancel_and_read, &probe, 16384, CZ_PRIO_NORMAL)) {
        CHECKEQ(cz_publish_file(path, data, sizeof(data), false, &probe.cancel), -CZ_ECANCELED);
        cz_sem_wait(&probe.done, -1);
        CHECK(probe.intact);
    } else CHECK(false);
    CHECKEQ(cz_write_file(src, data, sizeof(data)), 0);
    probe.cancel = probe.intact = false;
    if (cz_thread_create("copy-cancel", cancel_and_read, &probe, 16384, CZ_PRIO_NORMAL)) {
        CHECKEQ(cz_copy_file(src, path, false, &probe.cancel), -CZ_ECANCELED);
        cz_sem_wait(&probe.done, -1);
        CHECK(probe.intact && file_is(path, "old"));
    } else CHECK(false);
    CHECKEQ(cz_copy_file(src, path, true, NULL), -CZ_EEXIST);
    CHECKEQ(cz_unlink(src), 0);
    CHECKEQ(cz_copy_file(path, src, true, NULL), 0);
    CHECK(file_is(src, "old"));
    CHECKEQ(cz_unlink(src), 0);
    CHECKEQ(cz_publish_file(path, "+", 1, true, NULL), 0);
    CHECK(file_is(path, "old+"));
    CHECKEQ(cz_publish_file(path, NULL, 0, false, NULL), 0);
    CHECK(file_is(path, ""));
    CHECKEQ(cz_unlink(path), 0);
}

static void test_basic(const char *root)
{
    char base[64], p[128], q[128];
    cz_file_t *f;
    char buf[64];
    snprintf(base, sizeof(base), "%s/fstest", root);
    CHECKEQ(rm_rf(base), 0);
    CHECKEQ(cz_mkdir(base), 0);
    CHECKEQ(cz_mkdir(base), -CZ_EEXIST);

    snprintf(p, sizeof(p), "%s/a.txt", base);
    snprintf(q, sizeof(q), "%s/copy-src.bin", base);
    test_publish(p, q);
    test_stream(root, p);
    CHECKEQ(cz_write_file(p, "hello", 5), 0);
    CHECK(file_is(p, "hello"));
    CHECKEQ(cz_open(p, CZ_O_WRONLY | CZ_O_APPEND, &f), 0);
    CHECKEQ(cz_write(f, " world", 6), 6);
    CHECKEQ(cz_fsize(f), 11);
    cz_stat_t open_info;
    CHECKEQ(cz_fstat(f, &open_info), 0);
    CHECKEQ(open_info.size, 11);
    CHECK(!open_info.is_dir);
    CHECKEQ(cz_read(f, buf, 4), -CZ_EPERM);
    CHECKEQ(cz_close(f), 0);
    CHECK(file_is(p, "hello world"));

    CHECKEQ(cz_open(p, CZ_O_RDWR, &f), 0);
    CHECKEQ(cz_seek(f, 6, CZ_SEEK_SET), 6);
    CHECKEQ(cz_write(f, "W", 1), 1);
    CHECKEQ(cz_tell(f), 7);
    CHECKEQ(cz_seek(f, -3, CZ_SEEK_END), 8);
    memset(buf, 0, sizeof(buf));
    CHECKEQ(cz_read(f, buf, sizeof(buf)), 3);
    CHECK(strcmp(buf, "rld") == 0);
    CHECKEQ(cz_read(f, buf, sizeof(buf)), 0);           /* EOF */
    CHECKEQ(cz_seek(f, -1, CZ_SEEK_SET), -CZ_EINVAL);
    CHECKEQ(cz_ftruncate(f, 5), 0);
    CHECKEQ(cz_fsize(f), 5);
    CHECKEQ(cz_ftruncate(f, 8), 0);                     /* extend */
    CHECKEQ(cz_fsize(f), 8);
    CHECKEQ(cz_ftruncate(f, 5), 0);
    CHECKEQ(cz_fsync(f), 0);
    CHECKEQ(cz_close(f), 0);
    CHECK(file_is(p, "hello"));

    CHECKEQ(cz_open(p, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_EXCL, &f), -CZ_EEXIST);
    snprintf(q, sizeof(q), "%s/missing.txt", base);
    CHECKEQ(cz_open(q, CZ_O_RDONLY, &f), -CZ_ENOENT);
    CHECKEQ(cz_stat(q, &(cz_stat_t){0}), -CZ_ENOENT);
    CHECKEQ(cz_open(base, CZ_O_RDONLY, &f), -CZ_EISDIR);
    cz_dir_t *d;
    CHECKEQ(cz_opendir(p, &d), -CZ_ENOTDIR);

    cz_stat_t st;
    CHECKEQ(cz_stat(p, &st), 0);
    CHECK(!st.is_dir && st.size == 5);
    CHECKEQ(cz_stat(base, &st), 0);
    CHECK(st.is_dir);

    /* rename, also replacing an existing file */
    snprintf(q, sizeof(q), "%s/b.txt", base);
    CHECKEQ(cz_rename(p, q), 0);
    CHECKEQ(cz_stat(p, &st), -CZ_ENOENT);
    CHECK(file_is(q, "hello"));
    snprintf(p, sizeof(p), "%s/c.txt", base);
    CHECKEQ(cz_write_file(p, "ccc", 3), 0);
    CHECKEQ(cz_rename(q, p), 0);
    CHECK(file_is(p, "hello"));
    CHECKEQ(cz_open(p, CZ_O_WRONLY | CZ_O_TRUNC, &f), 0);
    CHECKEQ(cz_fsize(f), 0);
    cz_close(f);
    CHECKEQ(cz_write_file(p, "", 0), 0);
    CHECK(file_is(p, ""));

    /* directories */
    snprintf(q, sizeof(q), "%s/x/y/z", base);
    CHECKEQ(cz_mkdir_p(q), 0);
    CHECKEQ(cz_mkdir_p(q), 0);
    CHECKEQ(cz_stat(q, &st), 0);
    CHECK(st.is_dir);
    snprintf(q, sizeof(q), "%s/x", base);
    CHECKEQ(cz_unlink(q), -CZ_EBUSY);                   /* not empty */
    snprintf(q, sizeof(q), "%s/x/y/z", base);
    CHECKEQ(cz_unlink(q), 0);
    snprintf(q, sizeof(q), "%s/x/y", base);
    snprintf(p, sizeof(p), "%s/moved", base);
    CHECKEQ(cz_rename(q, p), 0);                        /* move a directory */
    CHECK(dir_has(base, "moved", true));
    CHECK(dir_has(base, "c.txt", false));
    snprintf(q, sizeof(q), "%s/moved/inside", base);
    CHECKEQ(cz_rename(p, q), -CZ_EINVAL);               /* into itself */

    /* UTF-8 long names: Japanese, spaces, a non-BMP character */
    static const char *names[] = { "日本語テスト.txt", "A long name with spaces.text",
                                   "\xF0\x9F\x8E\xB5 music.txt", "ÄÖÜ äöü ß.txt" };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(names); i++) {
        snprintf(p, sizeof(p), "%s/%s", base, names[i]);
        CHECKEQ(cz_write_file(p, names[i], strlen(names[i])), 0);
        CHECK(dir_has(base, names[i], false));
        CHECK(file_is(p, names[i]));
    }

    u64 total = 0, freeb = 0;
    CHECKEQ(cz_statfs(base, &total, &freeb), 0);
    CHECK(total > 0 && freeb <= total);

    /* unlink while open (RAM fs keeps the data until close) */
    snprintf(p, sizeof(p), "%s/open.txt", base);
    CHECKEQ(cz_write_file(p, "still here", 10), 0);
    CHECKEQ(cz_open(p, CZ_O_RDONLY, &f), 0);
    int ur = cz_unlink(p);
    CHECK(ur == 0 || ur == -CZ_EBUSY);                  /* FAT refuses (file lock) */
    memset(buf, 0, sizeof(buf));
    CHECKEQ(cz_read(f, buf, sizeof(buf)), 10);
    CHECKEQ(cz_close(f), 0);

    CHECKEQ(rm_rf(base), 0);
    CHECKEQ(cz_stat(base, &st), -CZ_ENOENT);
    CZ_LOGI(T, "basic ops on %s done", root);
}

/* ---------------------------------------------------------------- SD fixture */
static u8 pattern_byte(u32 i) { return (u8)((i * 7 + i / 512) & 255); }

static void test_sd_fixture(void)
{
    CHECK(file_is("/sd/hello.txt", "Hello from the SD card!\n"));
    CHECK(file_is("/sd/dir/nested.txt", "nested file\n"));
    CHECK(file_is("/sd/dir/sub/deep.txt", "deep\n"));
    CHECK(file_is("/sd/./dir/../hello.txt", "Hello from the SD card!\n"));
    CHECK(dir_has("/sd", "日本語のファイル名.txt", false));
    CHECK(file_is("/sd/日本語のファイル名.txt", "こんにちは世界\n"));
    CHECK(dir_has("/sd", "A rather long file name with spaces.text", false));
    CHECK(dir_has("/sd", "dir", true));
    CHECK(dir_has("/", "sd", true));
    CHECK(dir_has("/", "tmp", true));
    cz_stat_t st;
    CHECKEQ(cz_stat("/", &st), 0);
    CHECK(st.is_dir);
    CHECKEQ(cz_stat("/sd", &st), 0);
    CHECK(st.is_dir);
    CHECKEQ(cz_stat("/sd/hello.txt", &st), 0);
    CHECK(st.size == 24 && st.mtime > 1600000000);

    cz_file_t *f;
    CHECKEQ(cz_open("/sd/pattern.bin", CZ_O_RDONLY, &f), 0);
    CHECKEQ(cz_fsize(f), 1 << 20);
    u8 *buf = cz_malloc(5000);
    u32 pos = 0, bad = 0;
    for (;;) {
        ssize_t n = cz_read(f, buf, 4113);            /* odd size: partial sectors */
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] != pattern_byte(pos + (u32)i))
                bad++;
        pos += (u32)n;
    }
    CHECKEQ(pos, 1 << 20);
    CHECKEQ(bad, 0);
    CHECKEQ(cz_seek(f, 777777, CZ_SEEK_SET), 777777);
    CHECKEQ(cz_read(f, buf, 10), 10);
    for (int i = 0; i < 10; i++)
        CHECK(buf[i] == pattern_byte(777777 + i));
    CHECKEQ(cz_seek(f, 100, CZ_SEEK_SET), 100);       /* backwards */
    CHECKEQ(cz_read(f, buf, 1), 1);
    CHECK(buf[0] == pattern_byte(100));
    cz_close(f);
    cz_free(buf);

    cz_mount_info_t mi;
    bool found = false;
    for (int i = 0; cz_mount_get(i, &mi) == 0; i++)
        if (!strcmp(mi.mountpoint, "/sd")) {
            found = true;
            CHECK(!strcmp(mi.fstype, "fat32"));
            CHECK(!strcmp(mi.source, "sd0p1"));
            CHECK(!strcmp(mi.label, "CZTEST"));
        }
    CHECK(found);
    CZ_LOGI(T, "fixture checks done");
}

/* ---------------------------------------------------------------- raw block device */
static void test_raw(const char *tag)
{
    cz_blockdev_t *d = cz_blockdev_find("sd0");
    CHECK(d != NULL);
    if (!d)
        return;
    u8 *mbr = cz_memalign(64, 512);
    CHECKEQ(d->read(d, 0, 1, mbr), 0);
    CHECK(mbr[510] == 0x55 && mbr[511] == 0xAA);
    cz_free(mbr);
    /* LBA 64..191 lie between the MBR and the partition (LBA 2048) */
    const u32 n = 128;
    u8 *w = cz_memalign(64, n * 512 + 64), *r = cz_memalign(64, n * 512 + 64);
    u32 seed = (u32)cz_time_us();
    for (u32 i = 0; i < n * 512 + 64; i++)
        w[i] = (u8)((i * 13) ^ (seed >> (i & 7)));
    CHECKEQ(d->write(d, 64, n, w), 0);
    memset(r, 0, n * 512);
    CHECKEQ(d->read(d, 64, n, r), 0);                     /* multi-block, aligned */
    CHECK(memcmp(w, r, n * 512) == 0);
    CHECKEQ(d->write(d, 64, 7, w + 4), 0);                /* unaligned buffers */
    CHECKEQ(d->read(d, 64, 7, r + 4), 0);
    CHECK(memcmp(w + 4, r + 4, 7 * 512) == 0);
    for (u32 b = 0; b < 4; b++) {                         /* single blocks */
        CHECKEQ(d->read(d, 64 + b, 1, r), 0);
        CHECK(memcmp(w + 4 + b * 512, r, 512) == 0);
    }
    CHECKEQ(d->read(d, d->num_blocks, 1, r), -CZ_EINVAL);
    if (d->num_blocks > 2048 && n >= 80) {
        /* multi-block read over the SDHOST "hazardous sectors" (capacity - 64
         * and - 32: 250 us stop delay before the next data command), then
         * an immediate read that must still return the right data */
        CHECKEQ(d->read(d, d->num_blocks - 80, 80, r), 0);
        CHECKEQ(d->read(d, 64, 4, r), 0);
        CHECK(memcmp(w + 4, r, 4 * 512) == 0);
    }
    cz_free(w);
    cz_free(r);
    CZ_LOGI(T, "raw block test (%s) done", tag);
}

/* ---------------------------------------------------------------- throughput */
static void rate(char *out, size_t len, u64 bytes, u64 us)
{
    u64 kbps = us ? bytes * 1000000 / 1024 / us : 0;
    snprintf(out, len, "%llu.%02llu MiB/s", (unsigned long long)(kbps / 1024),
             (unsigned long long)((kbps % 1024) * 100 / 1024));
}

static void test_throughput(const char *path, u32 total, const char *tag)
{
    const u32 chunk = 64 * 1024;
    u8 *buf = cz_memalign(64, chunk);
    if (!buf)
        return;
    for (u32 i = 0; i < chunk; i++)
        buf[i] = (u8)(i ^ (i >> 8));
    cz_file_t *f;
    u64 t0 = cz_time_us();
    CHECKEQ(cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f), 0);
    for (u32 off = 0; off < total; off += chunk) {
        buf[0] = (u8)(off >> 16);
        CHECKEQ(cz_write(f, buf, chunk), chunk);
    }
    CHECKEQ(cz_close(f), 0);
    u64 tw = cz_time_us() - t0;
    t0 = cz_time_us();
    u32 bad = 0, got = 0;
    CHECKEQ(cz_open(path, CZ_O_RDONLY, &f), 0);
    for (u32 off = 0; off < total; off += chunk) {
        if (cz_read(f, buf, chunk) != (ssize_t)chunk) {
            bad++;
            break;
        }
        got += chunk;
        if (buf[0] != (u8)(off >> 16) || buf[chunk - 1] != (u8)((chunk - 1) ^ ((chunk - 1) >> 8)))
            bad++;
    }
    cz_close(f);
    u64 tr = cz_time_us() - t0;
    CHECKEQ(bad, 0);
    CHECKEQ(got, total);
    CHECKEQ(cz_unlink(path), 0);
    char a[24], b[24];
    rate(a, sizeof(a), total, tw);
    rate(b, sizeof(b), total, tr);
    CZ_LOGI(T, "throughput %s (%u KiB): write %s, read %s", tag, (unsigned)(total / 1024), a, b);
    cz_free(buf);
}

/* ---------------------------------------------------------------- concurrency */
static cz_sem_t done_sem;
static void writer(void *arg)
{
    int id = (int)(uintptr_t)arg;
    char p[64], line[32];
    snprintf(p, sizeof(p), "/sd/fstest_conc%d.txt", id);
    cz_file_t *f;
    if (cz_open(p, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f) == 0) {
        for (int i = 0; i < 400; i++) {
            int n = snprintf(line, sizeof(line), "%d:%04d\n", id, i);
            cz_write(f, line, (size_t)n);
            if ((i & 31) == 0)
                cz_fsync(f);
        }
        cz_close(f);
    }
    cz_sem_post(&done_sem);
}

static void lister(void *arg)
{
    (void)arg;
    for (int i = 0; i < 20; i++) {
        cz_dir_t *d;
        cz_dirent_t e;
        if (cz_opendir("/sd", &d) == 0) {
            while (cz_readdir(d, &e) == 1)
                ;
            cz_closedir(d);
        }
        cz_yield();
    }
    cz_sem_post(&done_sem);
}

static void test_concurrency(void)
{
    cz_sem_init(&done_sem, 0);
    cz_thread_create("fsw1", writer, (void *)1, 16 * 1024, CZ_PRIO_NORMAL);
    cz_thread_create("fsw2", writer, (void *)2, 16 * 1024, CZ_PRIO_NORMAL);
    cz_thread_create("fsls", lister, NULL, 16 * 1024, CZ_PRIO_NORMAL);
    for (int i = 0; i < 3; i++)
        CHECKEQ(cz_sem_wait(&done_sem, 20000), 0);
    for (int id = 1; id <= 2; id++) {
        char p[64], *d = NULL;
        size_t n = 0;
        snprintf(p, sizeof(p), "/sd/fstest_conc%d.txt", id);
        CHECKEQ(cz_read_file(p, &d, &n), 0);
        CHECKEQ(n, 400 * 7);
        bool ok = d != NULL;
        for (int i = 0; ok && i < 400; i++) {
            char want[16];
            snprintf(want, sizeof(want), "%d:%04d\n", id, i);
            ok = memcmp(d + i * 7, want, 7) == 0;
        }
        CHECK(ok);
        cz_free(d);
        CHECKEQ(cz_unlink(p), 0);
    }
    CZ_LOGI(T, "concurrency test done");
}

/* ---------------------------------------------------------------- settings */
static void test_settings(void)
{
    CHECKEQ(cz_setting_get_int("display.brightness", 0), 42);
    CHECKEQ(cz_setting_get_int("ssh.enabled", 0), 1);
    CHECK(strcmp(cz_setting_get("bt.name", ""), "Cardputer Test") == 0);
    CHECK(strcmp(cz_setting_get("no.such.key", "dflt"), "dflt") == 0);
    CHECKEQ(cz_setting_set("bad key=", "x"), -CZ_EINVAL);
    CHECKEQ(cz_setting_set("ok.key", "line\nbreak"), -CZ_EINVAL);
    CHECKEQ(cz_setting_set("selftest.hex", "0x10"), 0);
    CHECKEQ(cz_setting_get_int("selftest.hex", 0), 16);
    CHECKEQ(cz_setting_set("selftest.bool", "on"), 0);
    CHECKEQ(cz_setting_get_int("selftest.bool", 0), 1);
    CHECKEQ(cz_setting_set("selftest.text", "not a number"), 0);
    CHECKEQ(cz_setting_get_int("selftest.text", -7), -7);
    const char *p = cz_setting_get("selftest.text", NULL);
    CHECKEQ(cz_setting_set("selftest.text", "Grüße, 世界"), 0);
    CHECK(p && strcmp(p, "Grüße, 世界") == 0);            /* pointer stays valid */
    CHECKEQ(cz_setting_unset("selftest.bool"), 0);
    CHECK(cz_setting_get("selftest.bool", NULL) == NULL);

    int boots = cz_setting_get_int("selftest.boots", 0) + 1;
    CHECKEQ(cz_setting_set_int("selftest.boots", boots), 0);
    CHECK(cz_settings_dirty());
    cz_sleep_ms(2600);                                   /* debounced write-back */
    CHECK(!cz_settings_dirty());
    char *d = NULL;
    size_t n;
    CHECKEQ(cz_read_file("/sd/system/settings.ini", &d, &n), 0);
    char want[48];
    snprintf(want, sizeof(want), "selftest.boots=%d\n", boots);
    CHECK(d && strstr(d, want) != NULL);
    CHECK(d && strstr(d, "display.brightness=42\n") != NULL);
    cz_free(d);
    CHECKEQ(cz_settings_save(), 0);
    CZ_LOGI(T, "settings boots=%d", boots);
}

/* ---------------------------------------------------------------- RAM disk + mkfs */
typedef struct { cz_blockdev_t dev; u8 *mem; } ramdisk_t;
static int rd_read(cz_blockdev_t *d, u64 lba, u32 n, void *buf)
{
    ramdisk_t *r = d->priv;
    if (lba + n > d->num_blocks)
        return -CZ_EINVAL;
    memcpy(buf, r->mem + lba * 512, (size_t)n * 512);
    return 0;
}
static int rd_write(cz_blockdev_t *d, u64 lba, u32 n, const void *buf)
{
    ramdisk_t *r = d->priv;
    if (lba + n > d->num_blocks)
        return -CZ_EINVAL;
    memcpy(r->mem + lba * 512, buf, (size_t)n * 512);
    return 0;
}

static void test_ramdisk(void)
{
    static ramdisk_t rd;
    rd.mem = cz_calloc(1, 8 << 20);
    if (!rd.mem)
        return;
    rd.dev = (cz_blockdev_t){ .name = "ram0", .block_size = 512, .num_blocks = (8 << 20) / 512,
                              .read = rd_read, .write = rd_write, .priv = &rd };
    CHECKEQ(cz_blockdev_register(&rd.dev), 0);
    CHECKEQ(cz_format("ram0", "RAMDISK"), 0);
    CHECKEQ(cz_mount("/ram", "ram0"), 0);
    CHECK(cz_is_mounted("/ram"));
    CHECKEQ(cz_format("ram0", NULL), -CZ_EBUSY);
    cz_mount_info_t mi;
    bool found = false;
    for (int i = 0; cz_mount_get(i, &mi) == 0; i++)
        if (!strcmp(mi.mountpoint, "/ram")) {
            found = true;
            CHECK(!strcmp(mi.label, "RAMDISK"));
            CZ_LOGI(T, "ram disk: %s label %s", mi.fstype, mi.label);
        }
    CHECK(found);
    test_basic("/ram");
    cz_file_t *f;
    CHECKEQ(cz_open("/ram/keep.txt", CZ_O_WRONLY | CZ_O_CREAT, &f), 0);
    CHECKEQ(cz_umount("/ram"), -CZ_EBUSY);
    cz_close(f);
    CHECKEQ(cz_umount("/ram"), 0);
    CHECK(!cz_is_mounted("/ram"));
    CHECKEQ(cz_mount("/ram", "ram0"), 0);
    cz_stat_t st;
    CHECKEQ(cz_stat("/ram/keep.txt", &st), 0);
    CHECKEQ(cz_umount("/ram"), 0);
    rd.dev.num_blocks = 0;                               /* HAL cannot unregister */
}

/* ---------------------------------------------------------------- second controller */
static void test_other_controller(void)
{
    if (cz_platform() == CZ_PLATFORM_HW)
        return;
    cz_sd_info_t info;
    CHECKEQ(cz_sd_info(&info), 0);
    int orig = info.controller;
    int other = orig == CZ_SD_CTRL_SDHOST ? CZ_SD_CTRL_SDHCI : CZ_SD_CTRL_SDHOST;
    cz_blockdev_t *d = cz_blockdev_find("sd0");
    u8 *a = cz_memalign(64, 4096), *b = cz_memalign(64, 4096);
    CHECKEQ(d->read(d, 2048, 8, a), 0);
    CHECKEQ(cz_umount("/sd"), 0);
    CHECKEQ(cz_sd_reinit(other), 0);
    CHECKEQ(cz_sd_info(&info), 0);
    CHECKEQ(info.controller, other);
    CZ_LOGI(T, "switched to %s: %d-bit %u kHz %s", info.ctrl_name, info.bus_width,
            (unsigned)(info.clock_hz / 1000), info.dma ? "DMA" : "PIO");
    memset(b, 0, 4096);
    CHECKEQ(d->read(d, 2048, 8, b), 0);
    CHECK(memcmp(a, b, 4096) == 0);
    test_raw(info.ctrl_name);
    CHECKEQ(cz_mount("/sd", "sd0p1"), 0);
    CHECK(file_is("/sd/hello.txt", "Hello from the SD card!\n"));
    CHECKEQ(cz_write_file("/sd/fstest_ctrl.txt", "written via other controller", 28), 0);
    test_throughput("/sd/fstest_big.bin", 2 << 20, info.ctrl_name);
    CHECKEQ(cz_umount("/sd"), 0);
    CHECKEQ(cz_sd_reinit(orig), 0);
    CHECKEQ(cz_mount("/sd", "sd0p1"), 0);
    CHECK(file_is("/sd/fstest_ctrl.txt", "written via other controller"));
    CHECKEQ(cz_unlink("/sd/fstest_ctrl.txt"), 0);
    cz_free(a);
    cz_free(b);
}

/* ---------------------------------------------------------------- main */
static void selftest_thread(void *arg)
{
    (void)arg;
    cz_sleep_ms(300);
    CZ_LOGI(T, "starting storage self test");
    test_paths();
    test_basic("/tmp");
    if (cz_is_mounted("/sd")) {
        test_sd_fixture();
        test_basic("/sd");
        test_raw("default");
        cz_sd_info_t info;
        cz_sd_info(&info);
        test_throughput("/sd/fstest_big.bin", 4 << 20, info.dma ? "sdhost DMA" : "sdhost PIO");
        if (info.dma) {
            cz_sd_set_dma(false);
            test_throughput("/sd/fstest_big.bin", 4 << 20, "sdhost PIO");
            cz_sd_set_dma(true);
        }
        test_concurrency();
        test_settings();
        test_other_controller();
        cz_sd_info(&info);
        CZ_LOGI(T, "sd stats: %u reads (%llu KiB), %u writes (%llu KiB), cache %u/%u, errors %u",
                (unsigned)info.read_reqs, (unsigned long long)info.read_blocks / 2,
                (unsigned)info.write_reqs, (unsigned long long)info.write_blocks / 2,
                (unsigned)info.cache_hits, (unsigned)(info.cache_hits + info.cache_misses),
                (unsigned)info.errors);
        CHECKEQ(info.errors, 0);
    } else {
        CZ_LOGW(T, "no SD card mounted: SD tests skipped");
    }
    test_ramdisk();
    if (cz_is_mounted("/sd")) {
        char res[96];
        int n = snprintf(res, sizeof(res), "%s %d checks %d failures boots=%d\n",
                         fails ? "FAIL" : "PASS", checks, fails,
                         cz_setting_get_int("selftest.boots", 0));
        cz_mkdir_p("/sd/selftest");
        cz_write_file("/sd/selftest/result.txt", res, (size_t)n);
    }
    CZ_LOGI(T, "FS SELFTEST %s (%d checks, %d failures)", fails ? "FAIL" : "PASS", checks, fails);
}

static int fstest_init(void)
{
    cz_thread_create("fstest", selftest_thread, NULL, 64 * 1024, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(fstest_init, CZ_INIT_APP);
#endif
