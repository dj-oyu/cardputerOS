#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#include <cz/jsapp.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

#define APP_ROOT "/sd/apps"
#define NAME_BYTES 48
#define MAX_JS_APPS 16
#define MAX_JS_SIZE (1u << 20)

typedef struct {
    cz_app_t tile;
    char name[NAME_BYTES+1];
    char path[NAME_BYTES+sizeof(APP_ROOT "//main.js")];
} entry_t;
static entry_t entries[MAX_JS_APPS];

static bool valid(const char *name, size_t len)
{
    if (!len || len > NAME_BYTES || name[0] == '.' || name[0] == ' ' ||
        name[len-1] == '.' || name[len-1] == ' ') return false;
    for (size_t i = 0; i < len; i++)
        if ((u8)name[i] < 32 || strchr("/\\:*?\"<>|",name[i])) return false;
    return true;
}

static bool entry(entry_t *e, const char *name, size_t len)
{
    if (!valid(name,len)) return false;
    memcpy(e->name,name,len);
    e->name[len] = 0;
    snprintf(e->path,sizeof(e->path),APP_ROOT "/%s/main.js",e->name);
    e->tile = (cz_app_t){.id=e->path,.title=e->name,.glyph=(u8)*name < 128 ? *name : 'J'};
    return true;
}

int cz_jsapp_scan(const cz_app_t **out, int capacity)
{
    cz_dir_t *dir;
    if (capacity <= 0 || cz_opendir(APP_ROOT,&dir)) return 0;
    int n = 0;
    cz_dirent_t item;
    while (n < capacity && n < MAX_JS_APPS && cz_readdir(dir,&item) > 0) {
        entry_t *e = &entries[n];
        if (!item.is_dir || !entry(e,item.name,strlen(item.name))) continue;
        cz_stat_t st;
        if (cz_stat(e->path,&st) || st.is_dir || !st.size || st.size > MAX_JS_SIZE) continue;
        out[n++] = &e->tile;
    }
    cz_closedir(dir);
    return n;
}

static bool destination(entry_t *e, const char *source)
{
    const char *leaf = strrchr(source,'/');
    if (!leaf) return false;
    leaf++;
    const char *dot = strrchr(leaf,'.');
    if (!dot) return false;
    if (!strncmp(source,APP_ROOT "/",sizeof(APP_ROOT)) && dot-leaf == 4 && !strncasecmp(leaf,"main",4)) {
        const char *folder = source + sizeof(APP_ROOT);
        if (leaf > folder) return entry(e,folder,leaf-1-folder);
    }
    return entry(e,leaf,dot-leaf);
}

/* A directory becomes visible only when its complete main.js is published. */
int cz_jsapp_install(const char *source, const char *data, size_t length)
{
    entry_t e;
    if (!destination(&e,source) || !length || length > MAX_JS_SIZE) return -CZ_EINVAL;
    cz_stat_t st;
    int rc = cz_stat(e.path,&st);
    if (rc && rc != -CZ_ENOENT) return rc;
    if (!cz_ui_confirm(rc ? "Install app?" : "Replace installed app?",e.path)) return -CZ_ECANCELED;
    char dir[sizeof(e.path)];
    snprintf(dir,sizeof(dir),APP_ROOT "/%s",e.name);
    int flags = CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC | (rc ? CZ_O_EXCL : 0);
    if ((rc = cz_mkdir_p(dir))) return rc;
    cz_stage_t *stage;
    if ((rc = cz_stage_open(e.path,&stage,flags,NULL))) return rc;
    for (size_t pos = 0; pos < length && !rc; pos += 16384) {
        if (cz_ui_should_quit()) rc = -CZ_ECANCELED;
        else rc = cz_stage_write(stage,data+pos,CZ_MIN(16384u,length-pos));
        cz_yield();
    }
    if (!rc && cz_ui_should_quit()) rc = -CZ_ECANCELED;
    int end = cz_stage_finish(stage,!rc,NULL);
    if (!rc && !end) CZ_LOGI("jsapp","App installed");
    return rc ? rc : end;
}

/* Shell installation is exclusive, even when the destination already exists. */
static int install(cz_tty_t *tty, int argc, char **argv)
{
    char path[CZ_PATH_MAX];
    entry_t e;
    cz_stat_t st;
    if (argc != 2 || cz_shell_path(tty,argv[1],path,sizeof(path)) ||
        strncmp(path,"/sd/",4) || !destination(&e,path) ||
        (strcasecmp(strrchr(path,'.'),".js") && strcasecmp(strrchr(path,'.'),".mjs")) ||
        cz_stat(path,&st) || st.is_dir || !st.size || st.size > MAX_JS_SIZE) {
        cz_tty_puts(tty,"Usage: jsinstall /sd/Name.js (1 MiB max)\n");
        return 1;
    }
    char dir[sizeof(e.path)];
    snprintf(dir,sizeof(dir),APP_ROOT "/%s",e.name);
    int rc = cz_mkdir_p(dir);
    if (!rc) rc = cz_copy_file(path,e.path,true,NULL);
    if (rc) return cz_shell_error(tty,"jsinstall",e.path,rc);
    cz_tty_printf(tty,"Installed %s\n",e.path);
    return 0;
}
CZ_SHELL_CMD(jsinstall, "jsinstall /sd/Name.js - add an SD launcher app", install);
#endif
