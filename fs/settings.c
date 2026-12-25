/* Persistent settings: in-memory key/value table backed by
 * /sd/system/settings.ini, written back 2 s after the last change (and on
 * cz_settings_save()).  Without an SD card it works RAM-only.
 * Write-back is crash safe: settings.ini.new is written first and renamed
 * over settings.ini; a leftover .new is used when settings.ini is missing.
 * Returned value pointers stay valid (entries are never freed; values are
 * updated in place).  Also provides the `cfg` shell command.  (owner: fs/) */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/fs_settings.h>
#include <cz/fs_sd.h>
#include <cz/tty.h>
#include <string.h>
#include <stdio.h>
#include "fs_priv.h"

#define TAG "settings"
#define TMP_PATH CZ_SETTINGS_PATH ".new"
#define DEBOUNCE_MS 2000

typedef struct {
    char key[CZ_SETTING_KEY_MAX];
    char val[CZ_SETTING_VALUE_MAX];
    bool used;
    u32  mgen;          /* generation of the last change made in RAM */
} setting_t;

static setting_t **tab;
static int ntab, tabcap;
static u32 gen, saved_gen;
static cz_timer_t save_timer;
static cz_sem_t save_sem;
static bool started;
static cz_mutex_t save_lock = CZ_MUTEX_INIT(save_lock);

/* The card the settings came from.  Another one is left alone. */
typedef struct {
    u32 cid[4];
    u64 blocks;
    u32 serial;                 /* of the FAT volume */
} card_id_t;
static struct {
    bool known, foreign;
    card_id_t id;
    u32 insertion;              /* cz_sd_info(): the card that was looked at last */
} home;

static setting_t *find(const char *key)
{
    for (int i = 0; i < ntab; i++)
        if (strcmp(tab[i]->key, key) == 0)
            return tab[i];
    return NULL;
}

static bool is_blank(char c) { return c == ' ' || c == '\t'; }

/* Keys: 1..63 bytes, no '=' / line breaks, no leading or trailing blanks,
 * not starting with a comment or section character. */
static bool valid_key(const char *k)
{
    size_t n = k ? strlen(k) : 0;
    if (!n || n >= CZ_SETTING_KEY_MAX)
        return false;
    if (k[0] == '#' || k[0] == ';' || k[0] == '[' || is_blank(k[0]) || is_blank(k[n - 1]))
        return false;
    for (const char *p = k; *p; p++)
        if (*p == '=' || *p == '\n' || *p == '\r')
            return false;
    return true;
}

static bool valid_value(const char *v)
{
    if (!v || strlen(v) >= CZ_SETTING_VALUE_MAX)
        return false;
    return !strchr(v, '\n') && !strchr(v, '\r');
}

static setting_t *insert(const char *key)
{
    setting_t *e = find(key);
    if (e)
        return e;
    if (ntab == tabcap) {
        int nc = tabcap ? tabcap * 2 : 32;
        setting_t **nt = cz_realloc(tab, sizeof(*nt) * (size_t)nc);
        if (!nt)
            return NULL;
        tab = nt;
        tabcap = nc;
    }
    e = cz_calloc(1, sizeof(*e));
    if (!e)
        return NULL;
    strlcpy(e->key, key, sizeof(e->key));
    tab[ntab++] = e;
    return e;
}

static void save_timer_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    (void)arg;
    cz_sem_post(&save_sem);
}

static void schedule_save(setting_t *e)
{
    e->mgen = ++gen;
    if (started)
        cz_timer_start(&save_timer, DEBOUNCE_MS, 0, save_timer_cb, NULL);
}

/* ---------------------------------------------------------------- public API */
const char *cz_setting_get(const char *key, const char *def)
{
    setting_t *e = key ? find(key) : NULL;
    return (e && e->used) ? e->val : def;
}

static bool parse_int(const char *s, int *out)
{
    while (*s == ' ' || *s == '\t')
        s++;
    if (!strcasecmp(s, "true") || !strcasecmp(s, "yes") || !strcasecmp(s, "on")) {
        *out = 1;
        return true;
    }
    if (!strcasecmp(s, "false") || !strcasecmp(s, "no") || !strcasecmp(s, "off")) {
        *out = 0;
        return true;
    }
    bool neg = false;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    unsigned base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    long long v = 0;
    int digits = 0;
    for (;; s++, digits++) {
        int d;
        if (*s >= '0' && *s <= '9')
            d = *s - '0';
        else if (base == 16 && *s >= 'a' && *s <= 'f')
            d = *s - 'a' + 10;
        else if (base == 16 && *s >= 'A' && *s <= 'F')
            d = *s - 'A' + 10;
        else
            break;
        v = v * base + d;
        if (v > 0xFFFFFFFFll)
            return false;
    }
    while (*s == ' ' || *s == '\t')
        s++;
    if (!digits || *s)
        return false;
    *out = (int)(neg ? -v : v);
    return true;
}

int cz_setting_get_int(const char *key, int def)
{
    const char *v = cz_setting_get(key, NULL);
    int r;
    return (v && parse_int(v, &r)) ? r : def;
}

int cz_setting_set(const char *key, const char *value)
{
    if (!valid_key(key) || !valid_value(value))
        return -CZ_EINVAL;
    setting_t *e = find(key);
    if (e && e->used && strcmp(e->val, value) == 0)
        return 0;
    if (!e)
        e = insert(key);
    if (!e)
        return -CZ_ENOMEM;
    strlcpy(e->val, value, sizeof(e->val));
    e->used = true;
    schedule_save(e);
    return 0;
}

int cz_setting_set_int(const char *key, int value)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    return cz_setting_set(key, buf);
}

int cz_setting_unset(const char *key)
{
    setting_t *e = key ? find(key) : NULL;
    if (!e || !e->used)
        return -CZ_ENOENT;
    e->used = false;
    e->val[0] = 0;
    schedule_save(e);
    return 0;
}

int cz_setting_at(int idx, const char **key, const char **value)
{
    for (int i = 0, n = 0; i < ntab; i++) {
        if (!tab[i]->used)
            continue;
        if (n++ == idx) {
            if (key)
                *key = tab[i]->key;
            if (value)
                *value = tab[i]->val;
            return 1;
        }
    }
    return 0;
}

bool cz_settings_dirty(void) { return gen != saved_gen; }

static int load_file(bool file_wins);

static u32 card_id(card_id_t *id)
{
    cz_sd_info_t i;
    memset(id, 0, sizeof(*id));
    if (cz_sd_info(&i) == 0) {
        memcpy(id->cid, i.cid, sizeof(id->cid));
        id->blocks = i.blocks;
    }
    id->serial = cz__fat_serial("/sd");
    return i.insertion;
}

/* /sd is mounted and the VFS locked: is it the settings' own card?  Looks once
 * per insertion.  As long as the card stays in the slot it remains the same
 * one, even if a PC formatted it over USB. */
static bool at_home(void)
{
    card_id_t id;
    u32 ins = card_id(&id);
    if (home.known && ins == home.insertion) {
        if (!home.foreign)
            home.id = id;
        return !home.foreign;
    }
    home.insertion = ins;
    if (home.known) {
        home.foreign = memcmp(&id, &home.id, sizeof(id)) != 0;
        if (home.foreign)
            CZ_LOGW(TAG, "another SD card: the settings stay in memory (cfg adopt saves them there)");
        else
            load_file(false);                 /* it may have been edited elsewhere */
    } else {
        /* the first card since boot: what it says goes before what was changed
         * without a card */
        home.known = true;
        home.id = id;
        load_file(true);
    }
    return !home.foreign;
}

bool cz_sd_is_home(void)
{
    cz__vfs_lock();
    bool r = cz_is_mounted("/sd") && at_home();
    cz__vfs_unlock();
    return r;
}

bool cz__settings_mounted(void)
{
    bool r = cz_sd_is_home();
    if (r && cz_settings_dirty())
        cz_settings_save();
    return r;
}

int cz_settings_adopt(void)
{
    cz__vfs_lock();
    int r = cz_is_mounted("/sd") ? 0 : -CZ_ENODEV;
    if (r == 0) {
        home.insertion = card_id(&home.id);
        home.known = true;
        home.foreign = false;
        gen++;                                /* all of it is unsaved here */
    }
    cz__vfs_unlock();
    return r ? r : cz_settings_save();
}

int cz_settings_save(void)
{
    if (!cz_is_mounted("/sd"))
        return -CZ_ENODEV;
    cz_mutex_lock(&save_lock);
    cz__vfs_lock();                           /* the card cannot change in between */
    if (!cz_is_mounted("/sd") || !at_home()) {
        int e = cz_is_mounted("/sd") ? -CZ_EPERM : -CZ_ENODEV;
        cz__vfs_unlock();
        cz_mutex_unlock(&save_lock);
        return e;
    }
    u32 g = gen;
    size_t cap = 128;
    for (int i = 0; i < ntab; i++)
        if (tab[i]->used)
            cap += strlen(tab[i]->key) + strlen(tab[i]->val) + 2;
    char *buf = cz_malloc(cap);
    int r = buf ? 0 : -CZ_ENOMEM;
    if (buf) {
        /* snapshot without yielding: other threads may change the table
         * while the file is written */
        size_t n = (size_t)snprintf(buf, cap, "# CardputerOS settings: key=value, one per line\n");
        for (int i = 0; i < ntab; i++) {
            if (!tab[i]->used)
                continue;
            n += (size_t)snprintf(buf + n, cap - n, "%s=%s\n", tab[i]->key, tab[i]->val);
        }
        r = cz_mkdir_p("/sd/system");
        if (r == 0)
            r = cz_write_file(TMP_PATH, buf, n);
        if (r == 0)
            r = cz_rename(TMP_PATH, CZ_SETTINGS_PATH);
        cz_free(buf);
    }
    if (r == 0)
        saved_gen = g;
    cz__vfs_unlock();
    cz_mutex_unlock(&save_lock);
    if (r)
        CZ_LOGW(TAG, "save failed: %d", r);
    else
        CZ_LOGD(TAG, "saved %s", CZ_SETTINGS_PATH);
    return r;
}

/* ---------------------------------------------------------------- loading */
static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
        *--e = 0;
    return s;
}

static int parse_ini(char *data, bool file_wins)
{
    char section[CZ_SETTING_KEY_MAX] = "";
    int count = 0;
    if ((u8)data[0] == 0xEF && (u8)data[1] == 0xBB && (u8)data[2] == 0xBF)
        data += 3;                                   /* UTF-8 BOM */
    for (char *line = data; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        char *s = trim(line);
        line = nl ? nl + 1 : NULL;
        if (!*s || *s == '#' || *s == ';')
            continue;
        size_t n = strlen(s);
        if (s[0] == '[' && s[n - 1] == ']') {
            s[n - 1] = 0;
            strlcpy(section, trim(s + 1), sizeof(section));
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        size_t vl = strlen(v);
        if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') || (v[0] == '\'' && v[vl - 1] == '\''))) {
            v[vl - 1] = 0;
            v++;
        }
        char full[CZ_SETTING_KEY_MAX + 8];
        if (section[0])
            snprintf(full, sizeof(full), "%s.%s", section, k);
        else
            strlcpy(full, k, sizeof(full));
        if (!valid_key(full) || !valid_value(v))
            continue;
        setting_t *e = find(full);
        if (e && e->mgen > saved_gen && !file_wins)
            continue;                 /* changed in RAM since the last save: RAM wins */
        if (!e)
            e = insert(full);
        if (!e)
            return -CZ_ENOMEM;
        strlcpy(e->val, v, sizeof(e->val));
        e->used = true;
        count++;
    }
    return count;
}

static int load_file(bool file_wins)
{
    char *data = NULL;
    size_t len;
    int r = cz_read_file(CZ_SETTINGS_PATH, &data, &len);
    if (r == -CZ_ENOENT)
        r = cz_read_file(TMP_PATH, &data, &len);
    if (r) {
        CZ_LOGI(TAG, "no %s (%d): using defaults", CZ_SETTINGS_PATH, r);
        return r;
    }
    bool was_clean = gen == saved_gen;
    r = parse_ini(data, file_wins);
    cz_free(data);
    if (was_clean)
        saved_gen = gen;
    if (r >= 0)
        CZ_LOGI(TAG, "loaded %d settings from %s", r, CZ_SETTINGS_PATH);
    return r < 0 ? r : 0;
}

/* At boot: the card in the slot is the settings' own. */
int cz__settings_load(void)
{
    cz__vfs_lock();
    home.insertion = card_id(&home.id);
    home.known = true;
    home.foreign = false;
    int r = load_file(false);
    cz__vfs_unlock();
    return r;
}

int cz_settings_reload(void)
{
    cz__vfs_lock();
    int r = !cz_is_mounted("/sd") ? -CZ_ENODEV : at_home() ? load_file(false) : -CZ_EPERM;
    cz__vfs_unlock();
    return r;
}

static void settings_thread(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&save_sem, -1);
        if (cz_settings_dirty() && cz_sd_is_home())
            cz_settings_save();
    }
}

void cz__settings_start(void)
{
    if (started)
        return;
    cz_sem_init(&save_sem, 0);
    if (!cz_thread_create("settings", settings_thread, NULL, 16 * 1024, CZ_PRIO_LOW))
        return;
    started = true;
    if (cz_settings_dirty())          /* set before the filesystem was up */
        cz_timer_start(&save_timer, DEBOUNCE_MS, 0, save_timer_cb, NULL);
}

/* ---------------------------------------------------------------- shell */
static int cmd_cfg(cz_tty_t *t, int argc, char **argv)
{
    if (argc <= 1 || !strcmp(argv[1], "list")) {
        const char *k, *v;
        for (int i = 0; cz_setting_at(i, &k, &v); i++)
            cz_tty_printf(t, "%s=%s\n", k, v);
        if (cz_settings_dirty())
            cz_tty_printf(t, "(unsaved changes)\n");
        return 0;
    }
    if (!strcmp(argv[1], "get") && argc == 3) {
        const char *v = cz_setting_get(argv[2], NULL);
        if (!v)
            return 1;
        cz_tty_printf(t, "%s\n", v);
        return 0;
    }
    if (!strcmp(argv[1], "set") && argc >= 4) {
        char val[CZ_SETTING_VALUE_MAX] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3)
                strlcat(val, " ", sizeof(val));
            strlcat(val, argv[i], sizeof(val));
        }
        int r = cz_setting_set(argv[2], val);
        if (r)
            cz_tty_printf(t, "cfg: invalid key or value (%d)\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "unset") && argc == 3)
        return cz_setting_unset(argv[2]) ? 1 : 0;
    if (!strcmp(argv[1], "save")) {
        int r = cz_settings_save();
        if (r == -CZ_EPERM)
            cz_tty_printf(t, "cfg: this is another SD card; `cfg adopt` writes the settings to it\n");
        else if (r)
            cz_tty_printf(t, "cfg: save failed (%d)\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "adopt")) {
        int r = cz_settings_adopt();
        cz_tty_printf(t, r ? "cfg: cannot save (%d)\n" : "cfg: the settings are saved on this card now\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "reload"))
        return cz_settings_reload() ? 1 : 0;
    cz_tty_printf(t, "usage: cfg [list] | get KEY | set KEY VALUE | unset KEY | save | reload | adopt\n");
    return 2;
}
CZ_SHELL_CMD(cfg, "cfg [list|get|set|unset|save|reload|adopt] - system settings (settings.ini)", cmd_cfg);
