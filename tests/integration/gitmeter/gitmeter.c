/* Test-only user app. Requires a disposable store. The sd option uses /sd/gmb26. */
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

static int mixed_check(cz_tty_t *t)
{
    const char *path="/wt/perf/d0/code.c";
    cz_stage_t *stage;
    /* A competing replacement can release the original, uncommitted
     * payload. The private snapshot must remain usable. */
    if (cz_stage_update(path,&stage,NULL)) return 1;
    if (cz_publish_file(path,"other",5,false,NULL) ||
        cz_stage_finish(stage,true,NULL)) return 1;
    if (cz_stage_update(path,&stage,NULL) ||
        cz_stage_write_at(stage,"cancel",6,0,NULL) || cz_stage_finish(stage,false,NULL)) return 1;

    if (cz_stage_update(path,&stage,NULL)) return 1;
    cz_file_t *f=cz_stage_view(stage);
    i64 end=cz_seek(f,0,CZ_SEEK_END);
    u8 got[12];
    if (end<32768 ||
        cz_stage_write_at(stage,"56789",5,105,NULL) ||
        cz_stage_write_at(stage,"012",3,100,NULL) ||
        cz_stage_write_at(stage,"ABCDE",5,102,NULL) ||
        cz_stage_write_at(stage,"xyz",3,24000,NULL) ||
        cz_seek(f,100,CZ_SEEK_SET)!=100 || cz_read(f,got,10)!=10 || memcmp(got,"01ABCDE789",10) ||
        cz_seek(f,end+5000,CZ_SEEK_SET)!=end+5000 || cz_write(f,"tail",4)!=4 ||
        cz_seek(f,end+4992,CZ_SEEK_SET)!=end+4992 || cz_read(f,got,12)!=12 ||
        memcmp(got,"\0\0\0\0\0\0\0\0tail",12)) return 1;
    cz_shell_exec(t,"wtstats");
    if (cz_stage_finish(stage,true,NULL)) return 1;
    if (cz_stage_open(path,&stage,CZ_O_CREAT|CZ_O_APPEND|CZ_O_WRONLY,NULL) ||
        cz_stage_write(stage,"suffix",6) || cz_stage_append(stage,NULL)) return 1;
    return 0;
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

static int edit(cz_tty_t *t,int i,const char *mode)
{
    const char *path="/wt/perf/d0/code.c";
    u8 data[64];
    memset(data,i,sizeof data);
    bool scattered=!strcmp(mode,"scatter");
    unsigned flags=scattered ? CZ_O_RDWR : CZ_O_WRONLY|CZ_O_APPEND;
    u64 start=cz_time_us();
    unsigned probe=0;
    if (!strcmp(mode,"publish")) {
        if (cz_publish_file(path,data,sizeof data,true,NULL)) return 1;
    } else {
        cz_file_t *file;
        if (cz_open(path,flags,&file)) return 1;
        int rc=0;
        if (scattered) {
            for (int j=0;j<4 && !rc;j++) {
                int pos=((j*3+1)%4)*8192+(i*7919)%8100;
                rc=cz_seek(file,pos,CZ_SEEK_SET)!=pos || cz_write(file,data,16)!=16;
            }
        } else rc=cz_write(file,data,sizeof data)!=sizeof data;
        if (!rc) rc=cz_fsync(file);
        if (i==1 && !rc) {
            u64 before=cz_time_us();
            cz_shell_exec(t,"wtstats");
            probe=(unsigned)(cz_time_us()-before);
        }
        if (cz_close(file) || rc) return 1;
    }
    cz_tty_printf(t,"MEASURE save %u 64\n",(unsigned)(cz_time_us()-start)-probe);
    return 0;
}

/* Sample the same driver counters on both stock kernels, outside timed
 * regions. sdinfo reports cumulative whole KiB, rounded down. */
typedef struct { char text[768]; size_t len; } capture_t;

static int capture(cz_tty_t *t,const void *data,size_t n)
{
    capture_t *c=t->priv;
    size_t k=CZ_MIN(n,sizeof c->text-1-c->len);
    memcpy(c->text+c->len,data,k);
    c->len+=k;
    c->text[c->len]=0;
    return (int)n;
}

static int sample_sd(cz_tty_t *out)
{
    capture_t c={0};
    cz_tty_t tty={.read=idle,.write=capture,.priv=&c};
    int rc=cz_shell_exec(&tty,"sdinfo");
    cz_tty_release(&tty);
    char *line=strstr(c.text,"writes:");
    unsigned requests,kib;
    if (rc || !line || sscanf(line,"writes: %u requests, %u KiB",&requests,&kib)!=2)
        return 1;
    if (cz_shell_exec(out,"wtstats io")) return 1;
    cz_tty_printf(out,"SD %u %u\n",requests,kib);
    return 0;
}

static int meter(cz_tty_t *t,int argc,char **argv)
{
    unsigned bytes=0;
    cz_tty_t tmp={.read=idle,.write=sink,.priv=&bytes};
    char line[160];
    int rc=1;
    bool sd=argc>3 && !strcmp(argv[argc-1],"sd");
    if (sd) argc--;
    bool survey=argc>3 && !strcmp(argv[argc-1],"survey");
    if (survey) argc--;
    if ((argc!=3 && argc!=4) || cz_tty_set_onlcr(&tmp,false)) return 1;
    int count=atoi(argv[1]), groups=atoi(argv[2]);
    if (count<2 || count>64 || groups<1 || groups>32) goto out;
#define SAMPLE() do { if (sd && sample_sd(t)) goto out; } while(0)
#define RUN(label,...) do { \
    snprintf(line,sizeof line,__VA_ARGS__); bytes=0; \
    u64 start=cz_time_us(); int status=cz_shell_exec(&tmp,line); \
    unsigned elapsed=(unsigned)(cz_time_us()-start); \
    if (status) { cz_tty_printf(t,"failed %s (%d)\n",line,status); goto out; } \
    if (label[0]) cz_tty_printf(t,"MEASURE %s %u %u\n",label,elapsed,bytes); \
    if (label[0]) SAMPLE(); \
} while(0)
    SAMPLE();
    if (!sd) cz_shell_exec(t,"wtstats io");
    if (sd && argc==4 && strcmp(argv[3],"append") && strcmp(argv[3],"scatter")) goto out;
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
    SAMPLE();
    for (int i=0;i<count;i++) {
        if (i && argc==4 && !strcmp(argv[3],"patch")) {
            if (in_place(t,i)) goto out;
        } else if (i && argc==4 && strcmp(argv[3],"range")) {
            if (i==2) cz_shell_exec(&tmp,"wtstats reset");
            if (edit(t,i,argv[3])) goto out;
            SAMPLE();
            if (i==2) cz_shell_exec(t,"wtstats");
        } else RUN("save","cp /sd/%sv%d d0/code.c",sd ? "gmb26/" : "",i);
        if (survey && i==count-1) RUN("pending","czgit diff");
        RUN("add","czgit add d0/code.c");
        if (survey && i==count-1) RUN("cached","czgit diff --cached");
        RUN("commit","czgit commit -m edit%d",i);
        RUN("read","cat d0/code.c");
        RUN("status","czgit status --short");
        if (bytes) goto out;
        if (!i) {
            RUN("","czgit branch first main");
            RUN("","wtstats checkpoint");
            if (!sd) cz_shell_exec(t,"wtstats io");
            SAMPLE();
        }
    }
    RUN("checkpoint","wtstats checkpoint");
    if (!sd) cz_shell_exec(t,"wtstats io");
    for (int i=0;i<12;i++) RUN("switch","czgit switch %s",i%2 ? "main" : "first");
    if (argc==4 && !strcmp(argv[3],"range")) {
        RUN("","wtstats reset");
        if (range_check(t,count-1) || mixed_check(t)) goto out;
    }
    if (survey) {
        for (int i=0;i<5;i++) {
            RUN("log","czgit log");
            RUN("ls","czgit ls-files");
            RUN("diff","czgit diff first main");
        }
        for (int i=0;i<5;i++) {
            RUN("branch","czgit branch scratch main");
            RUN("attach","czgit worktree add tmpwt scratch");
            RUN("detach","czgit worktree remove tmpwt");
            RUN("delete","czgit branch -d scratch");
            RUN("grep","czgit grep file0-1");
        }
        RUN("plan","czgit gc --dry-run");
    }
    RUN("fsck","czgit fsck");
    if (!sd) cz_shell_exec(t,"wtstats io");
    rc=0;
out:
    cz_tty_release(&tmp);
    cz_tty_printf(t,"METER_DONE %d\n",rc);
    return rc;
}
CZ_SHELL_CMD(gitmeter,"gitmeter versions groups [mode] [survey] [sd]",meter);
