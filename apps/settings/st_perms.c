/* Settings > App permissions: what the apps of the card may use (include/cz/elfapp.h, services/elf).
 * A change counts from the app's next start. */
#include "settings.h"
#include <cz/elfapp.h>
#include <stdio.h>
#include <string.h>

static const struct { u32 bit; const char *label; } perms[] = {
    { CZ_PERM_NET, "Network" }, { CZ_PERM_FILES_READ, "Read your files" }, { CZ_PERM_FILES, "Read and change your files" },
    { CZ_PERM_MIC, "Microphone" }, { CZ_PERM_CAMERA, "Camera" }, { CZ_PERM_CLIPBOARD, "Clipboard" },
    { CZ_PERM_GPU, "3D graphics chip" },
};

static struct { char id[24], title[32]; u32 wants; } A;

static void app_build(ak_page_t *p)
{
    ak_page_clear(p);
    int now = CZ_MAX(cz_elfapp_perms(A.id), 0);
    for (size_t i = 0; i < CZ_ARRAY_SIZE(perms); i++)
        if (A.wants & perms[i].bit)
            ak_row_add(p, AK_ROW_TOGGLE, (int)i + 1, perms[i].label)->on = (now & perms[i].bit) != 0;
    ak_row_add(p, AK_ROW_INFO, 100, "Applies when it starts next")->disabled = true;
}

static void app_adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    (void)p;
    if (r->id < 1 || r->id > (int)CZ_ARRAY_SIZE(perms))
        return;
    u32 now = (u32)CZ_MAX(cz_elfapp_perms(A.id), 0), bit = perms[r->id - 1].bit;
    bool on = dir == 0 ? !r->on : dir > 0;
    cz_elfapp_set_perms(A.id, on ? now | bit : now & ~bit);
}

static ak_page_t app_page = { .title = A.title, .hint = ST_HINT_LIST, .build = app_build, .on_adjust = app_adjust };

static void list_build(ak_page_t *p)
{
    char id[24], title[32];
    u32 wants;
    int n = 0;
    ak_page_clear(p);
    for (int i = 0; cz_elfapp_get(i, id, title, &wants); i++, n++) {
        int now = cz_elfapp_perms(id);
        ak_row_t *r = ak_row_add(p, wants ? AK_ROW_NAV : AK_ROW_INFO, i + 1, title);
        u32 have = now < 0 ? 0 : (u32)now & wants;
        ak_row_value(r, "%s", !wants ? "asks for none" : now < 0 ? "not asked yet" : !have ? "none" : have == wants ? "all" : "some");
    }
    if (!n)
        ak_row_add(p, AK_ROW_INFO, 1000, "No apps on the card")->disabled = true;
}

static int list_enter(ak_page_t *p, ak_row_t *r)
{
    (void)p;
    if (r->id < 1000 && cz_elfapp_get(r->id - 1, A.id, A.title, &A.wants) && A.wants)
        return ak_page_run(&app_page) == AK_QUIT ? AK_QUIT : AK_STAY;
    return AK_STAY;
}

static ak_page_t list_page = { .title = "App permissions", .hint = ST_HINT_NAV, .build = list_build, .on_enter = list_enter };

int st_perms_run(void) { return ak_page_run(&list_page); }

void st_perms_summary(char *out, size_t n)
{
    char id[24], title[32];
    u32 wants;
    int k = 0;
    while (cz_elfapp_get(k, id, title, &wants))
        k++;
    snprintf(out, n, "%d app%s", k, k == 1 ? "" : "s");
}
