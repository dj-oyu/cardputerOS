/* Test-only user app. The host supplies a fresh disposable FAT image. */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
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

/* An independent SD file is the oracle for reads crossing the edit. */
static int range_check(cz_tty_t *t,int version)
{
    char name[32];
    snprintf(name,sizeof name,"/sd/v%d",version);
    cz_file_t *ref=NULL,*file=NULL;
    u8 want[64],got[64];
    int rc=1;
    if (cz_open(name,CZ_O_RDONLY,&ref) ||
        cz_open("/wt/perf/d0/code.c",CZ_O_RDWR,&file)) goto done;
    if (cz_seek(ref,8176,CZ_SEEK_SET)!=8176 || cz_read(ref,want,sizeof want)!=sizeof want ||
        cz_seek(file,8176,CZ_SEEK_SET)!=8176 || cz_read(file,got,sizeof got)!=sizeof got ||
        memcmp(want,got,sizeof got)) goto done;
    cz_shell_exec(t,"wtstats");
    memset(want+12,0xa5,16);
    if (cz_seek(file,8188,CZ_SEEK_SET)!=8188 || cz_write(file,want+12,8)!=8 ||
        cz_write(file,want+20,8)!=8 || cz_seek(file,8176,CZ_SEEK_SET)!=8176 ||
        cz_read(file,got,sizeof got)!=sizeof got || memcmp(want,got,sizeof got)) goto done;
    cz_shell_exec(t,"wtstats");
    if (cz_fsync(file)) goto done;
    cz_shell_exec(t,"wtstats");
    /* Repeat fsync on one handle, including return to a known root. */
    for (int i=0;i<2;i++) {
        want[16]^=0xff;
        if (cz_seek(file,8192,CZ_SEEK_SET)!=8192 || cz_write(file,want+16,1)!=1 ||
            cz_fsync(file) || cz_seek(file,8176,CZ_SEEK_SET)!=8176 ||
            cz_read(file,got,sizeof got)!=sizeof got || memcmp(want,got,sizeof got)) goto done;
    }
    rc=0;
done:
    if (ref && cz_close(ref)) rc=1;
    if (file && cz_close(file)) rc=1;
    if (rc || cz_open("/wt/perf/d0/code.c",CZ_O_RDONLY,&file)) return 1;
    rc=cz_seek(file,8176,CZ_SEEK_SET)!=8176 || cz_read(file,got,sizeof got)!=sizeof got ||
       memcmp(want,got,sizeof got);
    return cz_close(file) || rc;
}

static int in_place(cz_tty_t *t,int i)
{
    const char *path="/wt/perf/d0/code.c";
    u8 bytes[64];
    memset(bytes,i,16);
    int pos=i*7919%32000;
    cz_file_t *file;
    u64 start=cz_time_us();
    if (cz_open(path,CZ_O_RDWR,&file)) return 1;
    int rc=cz_seek(file,pos,CZ_SEEK_SET)!=pos || cz_write(file,bytes,16)!=16;
    if (cz_close(file) || rc) return 1;
    cz_tty_printf(t,"MEASURE save %u 16\n",(unsigned)(cz_time_us()-start));
    start=cz_time_us();
    if (cz_open(path,CZ_O_RDONLY,&file)) return 1;
    rc=cz_seek(file,pos,CZ_SEEK_SET)!=pos || cz_read(file,bytes,64)!=64;
    if (cz_close(file) || rc) return 1;
    cz_tty_printf(t,"MEASURE sample %u 64\n",(unsigned)(cz_time_us()-start));
    for (int j=0;j<16;j++) if (bytes[j]!=i) return 1;
    return 0;
}

static int meter(cz_tty_t *t,int argc,char **argv)
{
    unsigned bytes=0;
    cz_tty_t tmp={.read=idle,.write=sink,.priv=&bytes};
    char line[160];
    int rc=1;
    if ((argc!=3 && argc!=4) || cz_tty_set_onlcr(&tmp,false)) return 1;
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
        if (i && argc==4 && !strcmp(argv[3],"patch")) {
            if (in_place(t,i)) goto out;
        } else RUN("save","cp /sd/v%d d0/code.c",i);
        RUN("add","czgit add d0/code.c");
        RUN("commit","czgit commit -m edit%d",i);
        RUN("read","cat d0/code.c");
        RUN("status","czgit status --short");
        if (bytes) goto out;
        if (!i) RUN("","czgit branch first main");
    }
    for (int i=0;i<12;i++) RUN("switch","czgit switch %s",i%2 ? "main" : "first");
    if (argc==4 && !strcmp(argv[3],"range")) {
        RUN("","wtstats reset");
        if (range_check(t,count-1)) goto out;
    }
    RUN("fsck","czgit fsck");
    rc=0;
out:
    cz_tty_release(&tmp);
    cz_tty_printf(t,"METER_DONE %d\n",rc);
    return rc;
}
CZ_SHELL_CMD(gitmeter,"gitmeter versions groups",meter);
