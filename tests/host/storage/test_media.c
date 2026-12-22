/* The removable card, from the driver to the settings: sd_card.c and fs/ on a
 * fake host controller (fake_sd.c).
 *   test_media CARD_A CARD_B GPT_1 GPT_2                                    */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/fs_sd.h>
#include <cz/fs_settings.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include "fs_priv.h"
#include "fake_sd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKEQ(e, w) do { long long v_ = (long long)(e), w_ = (long long)(w); checks++; if (v_ != w_) { fails++; \
    printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #e, v_, w_); } } while (0)

extern u64 shim_skew_us, shim_activity_ms;
extern bool shim_threads, shim_exported;
extern char shim_note[];
extern int shim_notes, shim_player_stops;
extern const char *shim_playing;
extern cz_pm_listener_t shim_pm;
void cz__sd_host_init(void);
int  cz__media_pending(void);
void cz__media_step(void);

static fake_card_t A, B, G1, G2;

static void later(u32 ms) { shim_skew_us += (u64)ms * 1000; }
static void work(void) { for (int i = 0; i < 10 && cz__media_pending(); i++) cz__media_step(); }
static void touch(void) { shim_activity_ms = cz_time_ms(); }
static bool noted(const char *w) { return strstr(shim_note, w) != NULL; }
static int put(const char *path, const char *text) { return cz_write_file(path, text, strlen(text)); }
static bool is(const char *path, const char *text)
{
    char *d;
    size_t n;
    bool ok = cz_read_file(path, &d, &n) == 0 && n == strlen(text) && !memcmp(d, text, n);
    cz_free(d);
    return ok;
}
static u32 sum(const fake_card_t *c)
{
    u32 h = 2166136261u;
    for (u64 i = 0; i < c->blocks * 128; i++)
        h = (h ^ ((const u32 *)c->mem)[i]) * 16777619u;
    return h;
}
/* another card into the slot, found by the next access */
static int swap_to(fake_card_t *c)
{
    fake_insert(c);
    later(5000);
    touch();
    cz_stat_t st;
    cz_stat("/sd/x", &st);                       /* finds the old one gone */
    work();
    later(3000);
    touch();
    cz_stat("/sd/x", &st);
    work();
    return cz_sd_state();
}

static void test_pull(void)
{
    static u8 buf[256 * 1024];
    cz_file_t *r, *w, *big;
    cz_dir_t *d;
    cz_dirent_t e;
    CHECKEQ(put("/sd/keep.txt", "keep"), 0);
    CHECKEQ(cz_open("/sd/pattern.bin", CZ_O_RDONLY, &big), 0);
    CHECKEQ(cz_open("/sd/hello.txt", CZ_O_RDONLY, &r), 0);
    CHECKEQ(cz_open("/sd/w.txt", CZ_O_WRONLY | CZ_O_CREAT, &w), 0);
    CHECKEQ(cz_write(w, "abc", 3), 3);
    CHECKEQ(cz_opendir("/sd", &d), 0);
    CHECKEQ(cz_readdir(d, &e), 1);
    shim_playing = "/sd/music/a.mp3";
    int stops = shim_player_stops;
    u32 gen = cz_sd_media_gen(), cmds = fake_cmds;
    u64 t0 = cz_time_ms();
    fake_pull_in = 2;
    fake_partial = 3;
    ssize_t n = 0;
    for (int i = 0; i < 8 && n >= 0; i++)
        n = cz_read(big, buf, sizeof buf);
    CHECKEQ(n, -CZ_ENODEV);
    CHECK(cz_time_ms() - t0 < 200);              /* bounded, and not many commands */
    CHECK(fake_cmds - cmds < 40);
    CHECK(cz_sd_media_gen() != gen);
    CHECK(!cz_is_mounted("/sd"));
    CHECKEQ(cz_sd_state(), CZ_SD_ST_NONE);
    /* everything open is dead, without another command to the slot */
    cmds = fake_cmds;
    CHECKEQ(cz_read(r, buf, 10), -CZ_ENODEV);
    CHECKEQ(cz_write(w, "def", 3), -CZ_ENODEV);
    CHECKEQ(cz_fsync(w), -CZ_ENODEV);
    CHECKEQ(cz_seek(r, 0, CZ_SEEK_SET), -CZ_ENODEV);
    CHECKEQ(cz_fsize(r), -CZ_ENODEV);
    CHECKEQ(cz_ftruncate(w, 0), -CZ_ENODEV);
    CHECKEQ(cz_readdir(d, &e), -CZ_ENODEV);
    CHECKEQ(cz_vfs_sync_all(), 0);
    CHECKEQ(fake_cmds, cmds);
    cz_stat_t st;
    CHECK(cz_stat("/sd/hello.txt", &st) < 0);
    shim_notes = 0;
    work();                                      /* looks once more, then tells */
    CHECKEQ(shim_notes, 1);
    CHECK(noted("removed"));
    CHECKEQ(shim_player_stops, stops + 1);
    /* nobody does anything: few looks into the slot */
    cmds = fake_cmds;
    for (int i = 0; i < 600; i++) {              /* 10 minutes of a program that keeps trying */
        later(1000);
        cz_stat("/sd/hello.txt", &st);
    }
    printf("  empty slot: %u commands in 10 min of accesses every second\n", (unsigned)(fake_cmds - cmds));
    CHECK(fake_cmds - cmds < 150);
    cmds = fake_cmds;
    later(600000);
    CHECKEQ(fake_cmds, cmds);
    /* the card comes back: the next access after the user did something has it */
    fake_insert(&A);
    touch();
    CHECK(is("/sd/keep.txt", "keep"));
    shim_notes = 0;
    work();
    CHECKEQ(shim_notes, 1);
    CHECK(noted("mounted") && noted("Ready"));
    CHECKEQ(cz_read(r, buf, 10), -CZ_ENODEV);    /* old handles stay dead */
    CHECKEQ(cz_write(w, "def", 3), -CZ_ENODEV);
    CHECKEQ(cz_close(w), -CZ_ENODEV);            /* its data was not all written */
    CHECKEQ(cz_close(r), 0);
    CHECKEQ(cz_close(big), 0);
    CHECKEQ(cz_closedir(d), 0);
    CHECKEQ(put("/sd/w.txt", "new"), 0);         /* no lock left over from the old handle */
    CHECK(is("/sd/w.txt", "new"));
}

static void test_other_card(void)
{
    cz_file_t *w;
    CHECKEQ(cz_setting_set("test.a", "1"), 0);
    CHECKEQ(cz_settings_save(), 0);
    CHECK(cz_sd_is_home());
    CHECKEQ(cz_open("/sd/w.txt", CZ_O_RDWR, &w), 0);
    CHECKEQ(cz_write(w, "zzz", 3), 3);
    u32 before = sum(&B);
    CHECKEQ(swap_to(&B), CZ_SD_ST_MOUNTED);
    CHECK(noted("Another card"));
    CHECK(!cz_sd_is_home());
    CHECKEQ(cz_write(w, "zzz", 3), -CZ_ENODEV);
    CHECKEQ(cz_setting_set("test.b", "2"), 0);
    CHECKEQ(cz_settings_save(), -CZ_EPERM);
    CHECKEQ(cz_settings_reload(), -CZ_EPERM);
    CHECK(cz_settings_dirty());
    CHECKEQ(cz_close(w), -CZ_ENODEV);
    CHECKEQ(cz_vfs_sync_all(), 0);
    CHECK(is("/sd/hello.txt", "Hello from the SD card!\n"));
    CHECKEQ(cz_setting_get_int("test.a", 0), 1);
    CHECKEQ(cz_sd_eject(false), 0);
    CHECK(sum(&B) == before);                    /* not one sector changed */
    CHECKEQ(cz_sd_mount(NULL), 0);
    work();
    /* back to the first: the waiting change is saved there by itself */
    CHECKEQ(swap_to(&A), CZ_SD_ST_MOUNTED);
    CHECK(cz_sd_is_home());
    CHECK(!cz_settings_dirty());
    char *d;
    size_t n;
    CHECKEQ(cz_read_file(CZ_SETTINGS_PATH, &d, &n), 0);
    CHECK(d && strstr(d, "test.b=2"));
    cz_free(d);
    /* adopting another card is a decision of the user */
    CHECKEQ(swap_to(&B), CZ_SD_ST_MOUNTED);
    CHECKEQ(cz_settings_adopt(), 0);
    CHECK(cz_sd_is_home());
    CHECKEQ(cz_read_file(CZ_SETTINGS_PATH, &d, &n), 0);
    CHECK(d && strstr(d, "test.b=2"));
    cz_free(d);
    CHECKEQ(swap_to(&A), CZ_SD_ST_MOUNTED);
    CHECK(!cz_sd_is_home());
    CHECKEQ(cz_settings_adopt(), 0);
}

/* A file changed on a PC while the card was out: nothing old may be shown. */
static void test_changed(void)
{
    CHECKEQ(put("/sd/hello.txt", "one"), 0);
    CHECK(is("/sd/hello.txt", "one"));
    for (u64 i = 0; i < A.blocks; i++)
        if (!memcmp(A.mem + i * 512, "one", 4))
            memcpy(A.mem + i * 512, "two", 3);
    fake_insert(&A);                             /* out and in, quicker than anyone looked */
    later(2000);
    cz_file_t *f = NULL;
    CHECK(is("/sd/hello.txt", "two"));           /* noticed and mounted again by this access */
    CHECKEQ(cz_open("/sd/hello.txt", CZ_O_RDONLY, &f), 0);
    work();                                      /* tidying up must not take the new mount away */
    CHECK(noted("out for a moment"));
    CHECK(cz_is_mounted("/sd"));
    char b[4] = "";
    CHECKEQ(cz_read(f, b, 3), 3);
    CHECK(!strcmp(b, "two"));
    cz_close(f);
}

static void test_errors(void)
{
    u32 gen = cz_sd_media_gen();
    cz_file_t *f;
    static u8 buf[64 * 1024];
    CHECKEQ(cz_open("/sd/pattern.bin", CZ_O_RDONLY, &f), 0);
    for (int k = 1; k <= 3; k++) {               /* the retries, the re-identification */
        fake_errors = k;
        CHECKEQ(cz_read(f, buf, sizeof buf), (ssize_t)sizeof buf);
        CHECKEQ(cz_sd_media_gen(), gen);
    }
    fake_errors = 4;                             /* a bad sector is an I/O error, not a removal */
    CHECKEQ(cz_read(f, buf, sizeof buf), -CZ_EIO);
    CHECKEQ(cz_sd_media_gen(), gen);
    CHECK(cz_is_mounted("/sd"));
    fake_errors = 0;
    cz_close(f);
}

static void test_eject(void)
{
    cz_file_t *f;
    cz_stat_t st;
    CHECKEQ(cz_open("/sd/e.txt", CZ_O_RDWR | CZ_O_CREAT | CZ_O_TRUNC, &f), 0);
    CHECKEQ(cz_write(f, "eject", 5), 5);
    CHECKEQ(cz_sd_eject(false), -CZ_EBUSY);
    CHECK(cz_is_mounted("/sd"));
    CHECKEQ(cz_sd_eject(true), 0);
    CHECKEQ(cz_sd_state(), CZ_SD_ST_EJECTED);
    CHECKEQ(cz_write(f, "x", 1), -CZ_ENODEV);
    CHECKEQ(cz_close(f), -CZ_ENODEV);
    work();
    touch();
    later(10000);
    touch();
    CHECK(cz_stat("/sd/e.txt", &st) < 0);        /* an access does not bring it back */
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);          /* nor does waking up */
    work();
    CHECKEQ(cz_sd_state(), CZ_SD_ST_EJECTED);
    /* pulled and put back while asleep: waking mounts it, without "removed" */
    fake_insert(NULL);
    later(100);
    shim_note[0] = 0;
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);
    work();
    CHECKEQ(cz_sd_state(), CZ_SD_ST_NONE);
    CHECK(!noted("removed"));
    fake_insert(&A);
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);
    work();
    CHECKEQ(cz_sd_state(), CZ_SD_ST_MOUNTED);
    CHECK(is("/sd/e.txt", "eject"));             /* the forced eject had flushed it */
    /* pulled while asleep: waking says so */
    fake_insert(NULL);
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);
    work();
    CHECK(noted("removed"));
    CHECKEQ(cz_sd_eject(false), -CZ_ENODEV);
    CHECKEQ(cz_sd_mount(NULL), -CZ_ENODEV);
    fake_insert(&A);
    CHECKEQ(cz_sd_mount(NULL), 0);
    CHECKEQ(cz_sd_mount(NULL), 0);
    work();
    /* ejected, another one put in, `sd mount`: found at the first try */
    CHECKEQ(cz_sd_eject(false), 0);
    fake_insert(&B);
    CHECKEQ(cz_sd_mount(NULL), 0);
    work();
    CHECK(noted("Another card") && cz_is_mounted("/sd"));
    CHECKEQ(cz_sd_eject(false), 0);
    fake_insert(&A);
    CHECKEQ(cz_sd_mount(NULL), 0);
    work();
    CHECK(noted("Ready") && cz_is_mounted("/sd"));
    /* dim is not sleep */
    u32 cmds = fake_cmds;
    shim_pm(CZ_PM_DIM, CZ_PM_ACTIVE);
    work();
    CHECKEQ(fake_cmds, cmds);
}

/* USB drive: the card belongs to the PC. */
static void test_usb(void)
{
    cz_stat_t st;
    CHECKEQ(cz_umount("/sd"), 0);
    shim_exported = true;
    CHECKEQ(cz_sd_mount(NULL), -CZ_EBUSY);
    CHECKEQ(cz_sd_eject(true), -CZ_EBUSY);
    cz_blockdev_t *d = cz_blockdev_find("sd0");
    static u8 s[512];
    CHECKEQ(d->read(d, 0, 1, s), 0);
    fake_insert(NULL);                           /* pulled while the PC has it */
    CHECKEQ(d->read(d, 5, 1, s), -CZ_ENODEV);
    fake_insert(&B);                             /* and another one put in */
    u32 cmds = fake_cmds;
    CHECKEQ(d->write(d, 0, 1, s), -CZ_ENODEV);   /* the PC's sectors must not reach it */
    later(5000);
    touch();
    CHECK(cz_stat("/sd/x", &st) < 0);
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);
    work();
    CHECKEQ(fake_cmds, cmds);
    shim_exported = false;
    later(5000);
    touch();
    CHECKEQ(cz_stat("/sd/hello.txt", &st), 0);
    work();
    CHECKEQ(swap_to(&A), CZ_SD_ST_MOUNTED);
    /* the PC partitions the card anew */
    CHECK(cz_sd_is_home());
    CHECKEQ(cz_umount("/sd"), 0);
    u32 gen = cz_sd_media_gen();
    CHECKEQ(d->read(d, 0, 1, s), 0);
    s[446 + 16 + 4] = 0x83;                      /* a second partition */
    s[446 + 16 + 8] = 0;
    s[446 + 16 + 9] = 0x80;
    s[446 + 16 + 13] = 1;
    CHECKEQ(d->write(d, 0, 1, s), 0);
    cz_sd_cache_flush();
    CHECK(cz_sd_media_gen() != gen);
    CHECK(cz_blockdev_find("sd0p2") != NULL);
    s[446 + 16 + 4] = 0;
    CHECKEQ(d->write(d, 0, 1, s), 0);
    cz_sd_cache_flush();
    CHECK(!cz_blockdev_find("sd0p2"));
    CHECKEQ(cz_mount("/sd", "sd0p1"), 0);        /* what services/update does then */
    CHECK(cz_sd_is_home());                      /* it never left the slot */
    work();
}

static const char *source(void)
{
    static cz_mount_info_t mi;
    for (int i = 0; cz_mount_get(i, &mi) == 0; i++)
        if (!strcmp(mi.mountpoint, "/sd"))
            return mi.source;
    return "";
}

static void test_choice(void)
{
    /* empty ESP first, then two data partitions, the second with /system */
    CHECKEQ(swap_to(&G1), CZ_SD_ST_MOUNTED);
    CHECK(!strcmp(cz_sd_table_name(), "GPT"));
    CHECK(!strcmp(source(), "sd0p4"));
    CHECKEQ(cz_umount("/sd"), 0);
    CHECKEQ(cz_mount("/sd", "sd0p1"), 0);        /* a hint, not an order */
    CHECK(!strcmp(source(), "sd0p4"));
    CHECKEQ(cz_umount("/sd"), 0);
    CHECKEQ(cz_sd_mount("sd0p3"), 0);            /* an order */
    CHECK(!strcmp(source(), "sd0p3"));
    CHECKEQ(cz_umount("/sd"), 0);
    CHECK(cz_sd_mount("sd0p2") < 0);             /* a Linux partition is not even published */
    CHECKEQ(cz_sd_mount(NULL), 0);
    work();
    /* the ESP has CardputerOS, the data partition nothing; primary GPT broken */
    G2.mem[512 + 60] ^= 1;
    CHECKEQ(swap_to(&G2), CZ_SD_ST_MOUNTED);
    CHECK(!strcmp(cz_sd_table_name(), "GPT (backup copy)"));
    CHECK(!strcmp(source(), "sd0p1"));
    CHECKEQ(swap_to(&A), CZ_SD_ST_MOUNTED);
}

static u32 rnd(void)
{
    static u32 x = 0x2545F491;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

/* Random work on card A, pulled at random commands; B goes in now and then. */
static void test_random(int rounds)
{
    cz_file_t *f[4] = { 0 };
    cz_dir_t *d = NULL;
    cz_dirent_t e;
    static u8 buf[70000];
    u32 b0 = sum(&B), g0 = fake_unknown;
    int pulls = 0;
    for (int i = 0; i < rounds; i++) {
        char p[32];
        snprintf(p, sizeof p, "/sd/r%u.bin", (unsigned)(rnd() % 6));
        int k = (int)(rnd() % 4);
        switch (rnd() % 12) {
        case 0: case 1: if (!f[k]) cz_open(p, CZ_O_RDWR | CZ_O_CREAT, &f[k]); break;
        case 2: case 3: if (f[k]) cz_write(f[k], buf, rnd() % sizeof buf); break;
        case 4: if (f[k]) { cz_seek(f[k], 0, CZ_SEEK_SET); cz_read(f[k], buf, rnd() % sizeof buf); } break;
        case 5: if (f[k]) { cz_close(f[k]); f[k] = NULL; } break;
        case 6: cz_unlink(p); break;
        case 7: if (d) { cz_closedir(d); d = NULL; } else cz_opendir("/sd", &d); break;
        case 8: if (d) cz_readdir(d, &e); break;
        case 9: cz_setting_set_int("test.r", i); if (rnd() % 4 == 0) cz_settings_save(); break;
        case 10: later(rnd() % 4000); touch(); break;
        case 11: work(); break;
        }
        if (fake_slot && !fake_pull_in && rnd() % 40 == 0) {
            fake_pull_in = 1 + (int)(rnd() % 6);
            fake_partial = (int)(rnd() % 16);
        } else if (fake_slot && rnd() % 200 == 0) {
            fake_insert(NULL);                   /* pulled while idle */
            fake_pull_in = 0;
        }
        if (!fake_slot && rnd() % 6 == 0) {
            pulls++;
            /* B is read only as far as this test goes: only look at it */
            if (rnd() % 4 == 0) {
                for (int j = 0; j < 4; j++)
                    if (rnd() % 2 && f[j]) { cz_close(f[j]); f[j] = NULL; }
                swap_to(&B);
                for (int j = 0; j < 4; j++)      /* the handles of A write nowhere */
                    if (f[j]) {
                        CHECKEQ(cz_write(f[j], buf, 700), -CZ_ENODEV);
                        cz_close(f[j]);
                        f[j] = NULL;
                    }
                cz_settings_save();
                cz_vfs_sync_all();
                later(3000);
                touch();
                swap_to(NULL);
            }
            fake_insert(&A);
        }
    }
    for (int j = 0; j < 4; j++)
        if (f[j])
            cz_close(f[j]);
    if (d)
        cz_closedir(d);
    fake_pull_in = 0;
    CHECK(sum(&B) == b0);
    CHECKEQ(fake_unknown, g0);
    CHECKEQ(swap_to(&A), CZ_SD_ST_MOUNTED);
    CHECKEQ(put("/sd/last.txt", "fine"), 0);
    CHECK(is("/sd/last.txt", "fine"));
    printf("  random: %d steps, the card pulled %d times\n", rounds, pulls);
}

int main(int argc, char **argv)
{
    if (argc < 5 || fake_card_load(&A, argv[1], 0x11111111) || fake_card_load(&B, argv[2], 0x22222222) ||
        fake_card_load(&G1, argv[3], 0x33333333) || fake_card_load(&G2, argv[4], 0x44444444))
        return 2;
    /* boot without a card; a setting changed meanwhile; then the first card */
    shim_threads = true;
    cz__sd_host_init();
    CHECKEQ(cz__ramfs_mount("/tmp", CZ_RAMFS_DEFAULT_MAX), 0);
    CHECK(cz_mount("/sd", "sd0") < 0);
    cz__settings_start();
    cz__media_start();
    CHECKEQ(cz_setting_set("ssh.enabled", "0"), 0);        /* the card says 1 */
    CHECKEQ(cz_setting_set("test.early", "5"), 0);
    CHECKEQ(cz_settings_save(), -CZ_ENODEV);
    CHECKEQ(cz_sd_state(), CZ_SD_ST_NONE);
    fake_insert(&A);
    shim_pm(CZ_PM_SLEEP, CZ_PM_ACTIVE);
    work();
    CHECKEQ(cz_sd_state(), CZ_SD_ST_MOUNTED);
    CHECKEQ(cz_setting_get_int("ssh.enabled", -1), 1);
    CHECKEQ(cz_setting_get_int("test.early", 0), 5);
    CHECK(!cz_settings_dirty());

    test_pull();
    test_other_card();
    test_changed();
    test_errors();
    test_eject();
    test_usb();
    test_choice();
    CHECKEQ(fake_unknown, 0);
    test_random(argc > 5 ? atoi(argv[5]) : 20000);
    CHECKEQ(cz_umount("/sd"), 0);

    fake_card_free(&A);
    fake_card_free(&B);
    fake_card_free(&G1);
    fake_card_free(&G2);
    printf("removable card: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
