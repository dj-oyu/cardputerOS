/* Host test of what ELF apps may touch (services/elf/policy.c): every spelling
 * FAT has for a name, the folders that boot the device or hold its secrets,
 * settings keys. */
#include "proc.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;
static void path(int line, u32 perms, const char *p, int read, int write, const char *want)
{
    char out[CZ_PATH_MAX];
    int r = policy_path("me", perms, p, false, out) == 0;
    int same = !r || !want || !strcmp(out, want);
    int w = policy_path("me", perms, p, true, out) == 0;
    checks++;
    if (r != read || w != write || !same) {
        failures++;
        printf("FAIL line %d: '%s' perms %x: read %d (want %d), write %d (want %d), is '%s'\n", line, p, perms, r,
               read, w, write, out);
    }
}
#define PATH(perms, p, r, w, want) path(__LINE__, perms, p, r, w, want)
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    const u32 R = CZ_PERM_FILES_READ, W = CZ_PERM_FILES, ALL = CZ_PERM_ALL;
    for (u32 i = 0; i < 2; i++) {                                    /* its own folder: always */
        u32 p = i ? ALL : 0;
        PATH(p, "a.txt", 1, 1, "/sd/apps/data/me/a.txt");
        PATH(p, "d/x.py", 1, 1, "/sd/apps/data/me/d/x.py");
        PATH(p, "/sd/apps/data/me/x", 1, 1, "/sd/apps/data/me/x");
        PATH(p, "", 1, 0, "/sd/apps/data/me");
        PATH(p, ".", 1, 0, "/sd/apps/data/me");
        PATH(p, "../me/y", 1, 1, "/sd/apps/data/me/y");
        PATH(p, "../meow/y", 0, 0, NULL);                            /* other apps: never */
        PATH(p, "..", 0, 0, NULL);
        PATH(p, "/sd/apps/other.elf", 0, 0, NULL);
        PATH(p, "/SD/APPS/other.elf", 0, 0, NULL);
        PATH(p, "/sd/system/settings.ini", 0, 0, NULL);              /* secrets: never */
        PATH(p, "/sd/SyStEm/settings.ini", 0, 0, NULL);
        PATH(p, "/sd/system", 0, 0, NULL);
        PATH(p, "/sd/./system//ssh/key", 0, 0, NULL);
        PATH(p, "/sd/music/../system/x", 0, 0, NULL);
        PATH(p, "/sd/SYSTEM~1/x", 0, 0, NULL);
        PATH(p, "/sd/system./x", 0, 0, NULL);
        PATH(p, "/sd/system /x", 0, 0, NULL);
        PATH(p, "/sd/\xC5\xBFystem/x", 0, 0, NULL);                  /* long s */
        PATH(p, "/sd/s\xC0\xB9stem/x", 0, 0, NULL);                  /* overlong */
        PATH(p, "/sd/system\\x", 0, 0, NULL);
        PATH(p, "/sd/x:y", 0, 0, NULL);
        PATH(p, "a\nb", 0, 0, NULL);
        PATH(p, "a.", 0, 0, NULL);
    }
    PATH(0, "/sd/music/a.wav", 0, 0, NULL);                          /* the card: by permission */
    PATH(R, "/sd/music/a.wav", 1, 0, "/sd/music/a.wav");
    PATH(W, "/sd/music/a.wav", 1, 1, "/sd/music/a.wav");
    PATH(CZ_PERM_NET | CZ_PERM_MIC, "/sd/music/a.wav", 0, 0, NULL);
    PATH(R, "/sd/systems/x", 1, 0, NULL);
    PATH(R, "/", 1, 0, "/");
    PATH(W, "/tmp/x", 1, 1, "/tmp/x");
    PATH(W, "/tmp", 1, 0, "/tmp");
    PATH(ALL, "/sd/kernel8.img", 1, 0, NULL);                        /* what boots: read only */
    PATH(ALL, "/sd/config.txt", 1, 0, NULL);
    PATH(ALL, "/sd/music", 1, 0, NULL);
    PATH(ALL, "/sd/firmware/x.bin", 1, 0, NULL);
    PATH(ALL, "/sd/OVERLAYS/x.dtbo", 1, 0, NULL);
    PATH(ALL, "/sd/update/x.bin", 1, 0, NULL);
    PATH(ALL, "/sd/lib/x.txt", 1, 0, NULL);
    PATH(ALL, "/sd/zclaw/x.mjs", 1, 0, NULL);
    PATH(ALL, "/sd/docs/x.TSX", 1, 0, NULL);
    PATH(ALL, "/sd/docs/x.py", 1, 0, NULL);                          /* what others run */
    PATH(ALL, "/sd/docs/x.SH", 1, 0, NULL);
    PATH(ALL, "/sd/docs/x.pyx", 1, 1, NULL);
    PATH(ALL, "/sd/docs/x.py/y", 1, 1, NULL);

    char k[64];
    CHECK(policy_setting("me", "ssh.password", false, k, sizeof k) == 0 && !strcmp(k, "app.me/ssh.password"));
    CHECK(policy_setting("me", "time.24h", false, k, sizeof k) == 0 && !strcmp(k, "time.24h"));
    CHECK(policy_setting("me", "time.24h", true, k, sizeof k) < 0);
    CHECK(policy_setting("me", "", true, k, sizeof k) < 0);
    CHECK(policy_setting("me", "a=b", true, k, sizeof k) < 0);
    CHECK(policy_setting("me", "a\nb", true, k, sizeof k) < 0);
    CHECK(policy_setting("me", "../x", true, k, sizeof k) < 0);
    CHECK(policy_setting("me", "a-key-that-is-much-too-long-for-the-buffer-that-it-has-to-go-into-now", true, k, sizeof k) < 0);

    CHECK(policy_id_ok("my-app_2") && policy_id_ok("a.b"));
    CHECK(!policy_id_ok("") && !policy_id_ok("..") && !policy_id_ok("a/b") && !policy_id_ok("A") && !policy_id_ok("a.") &&
          !policy_id_ok("a..b") && !policy_id_ok(".a") && !policy_id_ok("a b"));
    printf("policy: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
