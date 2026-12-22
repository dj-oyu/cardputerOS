/* Test-only user app. The host supplies a fresh disposable FAT image. */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void noop(void *arg) { (void)arg; }
CZ_APP(gitmeter, .title="gitmeter", .main=noop, .glyph='T', .color=CZ_RGB(40,170,150), .order=90);

static int idle(cz_tty_t *t,void *p,size_t n,int ms)
{
    (void)t; (void)p; (void)n; (void)ms;
    return 0;
}

static int sink(cz_tty_t *t,const void *data,size_t n)
{
    (void)data;
    *(unsigned *)t->priv+=n;
    return (int)n;
}

static int meter(cz_tty_t *t,int argc,char **argv)
{
    unsigned bytes=0;
    cz_tty_t tmp={.read=idle,.write=sink,.priv=&bytes};
    char line[160];
    int rc=1;
    if (argc!=3 || cz_tty_set_onlcr(&tmp,false)) return 1;
    int count=atoi(argv[1]), groups=atoi(argv[2]);
    if (count<2 || count>64 || groups<1 || groups>32) goto out;
#define RUN(label,...) do { \
    snprintf(line,sizeof line,__VA_ARGS__); bytes=0; \
    u64 start=cz_time_us(); int status=cz_shell_exec(&tmp,line); \
    unsigned elapsed=(unsigned)(cz_time_us()-start); \
    if (status) { cz_tty_printf(t,"failed %s (%d)\n",line,status); goto out; } \
    if (label[0]) cz_tty_printf(t,"MEASURE %s %u %u\n",label,elapsed,bytes); \
} while(0)
    RUN("","czgit init");
    RUN("","czgit checkout main perf");
    RUN("","cd /wt/perf");
    for (int i=0;i<groups;i++) {
        RUN("","mkdir d%d",i);
        for (int j=0;j<8;j++) RUN("","echo file%d-%d > d%d/f%d",i,j,i,j);
        for (int j=0;j<8;j+=4)
            RUN("","czgit add d%d/f%d d%d/f%d d%d/f%d d%d/f%d",i,j,i,j+1,i,j+2,i,j+3);
    }
    RUN("","czgit commit -m seed");
    for (int i=0;i<count;i++) {
        RUN("save","cp /sd/v%d d0/code.c",i);
        RUN("add","czgit add d0/code.c");
        RUN("commit","czgit commit -m edit%d",i);
        RUN("read","cat d0/code.c");
        RUN("status","czgit status --short");
        if (bytes) goto out;
        if (!i) RUN("","czgit branch first main");
    }
    for (int i=0;i<12;i++) RUN("switch","czgit switch %s",i%2 ? "main" : "first");
    RUN("fsck","czgit fsck");
    rc=0;
out:
    cz_tty_release(&tmp);
    cz_tty_printf(t,"METER_DONE %d\n",rc);
    return rc;
}
CZ_SHELL_CMD(gitmeter,"gitmeter versions groups",meter);
