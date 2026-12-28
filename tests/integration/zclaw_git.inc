/* Append to zclaw.c in an isolated hardware-test build only. */
#include <cz/power_pm.h>
static int gitprobe(cz_tty_t *tty,int argc,char **argv)
{
    if (argc!=2) return 1;
    cz_pm_wake();
    cz_sleep_ms(200);
    const char *arg=argv[1];
    /* Copy examples/zclaw/focus/{App.tsx,logic.ts,Meter.tsx} into zgt24.
     * Run gitprobe gui. Replace App.tsx with tests/integration/zclaw_buttons.tsx
     * and run gitprobe buttons to replay focus/check.json. */
    if (!strcmp(arg,"gui") || !strcmp(arg,"buttons")) {
        bool buttons=!strcmp(arg,"buttons");
        char state[512]={0};
        int rc=cz_zclaw_probe("/wt/zgt24/App.tsx",buttons?"EEEEEEREL":"",state,sizeof state);
        cz_tty_printf(tty,"probe rc=%d %s\n",rc,state);
        return rc || strcmp(state,buttons?"[0,1,2,3,4,5,5,7,8,0]":"[0]");
    }
    if (!strcmp(arg,"ctrl-l")) {
        const cz_app_t *fg=cz_ui_foreground();
        if (!fg || strcmp(fg->id,"zcode")) return 1;
        cz_key_event_t k={.code=CZ_KEY_L,.mods=CZ_MOD_CTRL,.ch='l',.action=CZ_KEY_PRESSED};
        cz_ui_inject_key(&k);
        k.action=CZ_KEY_RELEASED;
        cz_ui_inject_key(&k);
        cz_sleep_ms(1500);
        fg=cz_ui_foreground();
        cz_tty_printf(tty,"foreground=%s path=%s\n",fg?fg->id:"none",zclaw.path);
        return !fg || strcmp(fg->id,"zclaw");
    }
    if (!strcmp(arg,"open")) return cz_zcode_from_zclaw("/wt/zgt24/probe.ts");
    if (!strcmp(arg,"status")) {
        cz_tty_printf(tty,"busy=%d awaiting=%d result=%s reply=%s\n",zclaw.busy,zclaw.awaiting,zclaw.result,zclaw.reply);
        return 0;
    }
    if (!strcmp(arg,"yes") || !strcmp(arg,"no")) {
        if (!zclaw.awaiting || strcmp(project,"zgt24")) return 1;
        cz_tty_printf(tty,"decision %s on %s\n",arg,details);
        granted=!strcmp(arg,"yes");
        zclaw.awaiting=false;
        cz_sem_post(&decision);
        return 0;
    }
    if (zclaw.busy || *zclaw.draft) return 1;
    strlcpy(project,"zgt24",sizeof project);
    if (!strcmp(arg,"auto")) return !start_request("auto",AUTO);
    if (!strcmp(arg,"read")) return !start_request("read",REVIEW);
    if (!strcmp(arg,"ask")) return !start_request("ask",ASK);
    if (!strcmp(arg,"live")) return !start_request("gitツールでstatus --shortとlog --onelineを確認し、最新コミット名と変更の有無を日本語で報告して。",REVIEW);
    return 1;
}
CZ_SHELL_CMD(gitprobe,"gitprobe test",gitprobe);
