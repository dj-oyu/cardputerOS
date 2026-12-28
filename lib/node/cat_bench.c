/* Isolate the benchmark from the live chat's mesh, lights and timers. */
#ifdef CZ_AVATAR_CAT_BENCH
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/tgl.h>
#include <string.h>
#include "../../gui/webgl/native_probe.h"
/* The normal profiler overrides pose time, so do not use it for pairs. */
#undef CZ_AVATAR_CAT_PROFILE
#define CAT_MEASURE
static u64 cat_prepared;
static unsigned cat_vertices;
#include "avatar_cat.h"

enum { NPIX=AVATAR_CAT_W*AVATAR_CAT_H };

static int cat_pair(cz_tty_t *tty,int skin,int j,u16 *images)
{
    float t=(j+1)*.22f,yaw=.48f*sinf(t*1.32f);
    unsigned elapsed[2],prep[2],verts[2];
    for(int k=0;k<2;k++){
        int path=(j+1+k)&1;
        cat_use_gl=path;
        u64 begin=cz_time_us();
        if(!avatar_cat_draw(images+path*NPIX,skin,t,yaw,2,t))return 1+path;
        elapsed[path]=cz_time_us()-begin;
        prep[path]=cat_prepared-begin;
        verts[path]=cat_vertices;
        cz_yield();
    }
    gl_native_stats stats=cz_webgl_probe_native(avatar_cat.gl,false);
    if(stats.direct!=(unsigned)(j+2) || verts[0]!=verts[1])return 3;
    unsigned changed=0,bad=0,lit=0;
    for(int i=0;i<NPIX;i++){
        unsigned a=images[i],b=images[i+NPIX];
        if(a)lit++;
        if(a==b)continue;
        changed++;
        int r=(int)(a>>11)-(int)(b>>11),g=(int)((a>>5)&63)-(int)((b>>5)&63);
        int blue=(int)(a&31)-(int)(b&31);
        if(r>1||r< -1||g>1||g< -1||blue>1||blue< -1)bad++;
    }
    cz_tty_printf(tty,"cat skin=%d j=%d vertices=%u direct=%u gl=%u prep=%u/%u lit=%u diff=%u bad=%u\n",
        skin,j,verts[0],elapsed[0],elapsed[1],prep[0],prep[1],lit,changed,bad);
    if(j==4 && skin==2 && cz_write_file("/tmp/cat-pair.565",images,NPIX*4))return 4;
    return !lit || bad>lit/100 ? 5 : 0;
}

/* Restart the lighting worker and both feedback targets before each pass.
 * Each side sees the same time series, not the preceding backend's history. */
static int cat_scene(cz_tty_t *tty,bool reverse)
{
    enum { FRAMES=10 };
    u16 *images=cz_malloc(2*FRAMES*NPIX*sizeof(u16));
    if(!images)return 6;
    unsigned times[2][FRAMES];
    int rc=0;
    for(int pass=0;!rc && pass<2;pass++){
        int path=pass^(int)reverse;
        cat_use_gl=path;
        if(!avatar_cat_load(2) || !avatar_cat.gpu)rc=7;
        for(int j=0;!rc && j<FRAMES;j++){
            float t=.6f+j/30.f;
            u16 *out=images+(path*FRAMES+j)*NPIX;
            u64 start=cz_time_us();
            bool ok=avatar_cat_draw(out,2,t,.48f*sinf(t*1.32f),2,t);
            times[path][j]=(unsigned)(cz_time_us()-start);
            if(!ok || avatar_cat.disabled || !avatar_cat.ok || !avatar_cat.valid ||
               !avatar_cat.uniforms[40])rc=9;
            if(!rc && path && cz_webgl_probe_native(avatar_cat.gl,false).direct!=(unsigned)(j+1))
                rc=3;
            cz_yield();
        }
        avatar_cat_close();
        if(cz_heap_check())rc=8;
    }
    for(int j=0;!rc && j<FRAMES;j++){
        const u16 *a=images+j*NPIX,*b=a+FRAMES*NPIX;
        int diff=0;
        for(int i=0;i<NPIX;i++)diff+=a[i]!=b[i];
        cz_tty_printf(tty,"scene j=%d direct=%u gl=%u diff=%d\n",j,times[0][j],times[1][j],diff);
        if(diff>NPIX/100)rc=10;
        if(j==6 && (cz_write_file("/tmp/cat-direct.565",a,NPIX*2) ||
                    cz_write_file("/tmp/cat-gl.565",b,NPIX*2)))rc=4;
    }
    cz_free(images);
    return rc;
}

static int catbench(cz_tty_t *tty,int argc,char **argv)
{
    static bool running;
    bool scene=argc==2 && (!strcmp(argv[1],"scene") || !strcmp(argv[1],"reverse"));
    if((argc!=1 && !scene) || running || cz_is_emulated() || cz_v3d_busy())return 1;
    running=true;
    if(scene){
        int stage=cat_scene(tty,!strcmp(argv[1],"reverse"));
        running=false;
        cz_tty_printf(tty,"catbench scene stage=%d\n",stage);
        return !!stage;
    }
    u16 *images=cz_malloc(NPIX*4);
    int rc=images?0:6;
    const int skins[]={0,1,2,5,9};
    for(unsigned i=0;!rc && i<CZ_ARRAY_SIZE(skins);i++){
        avatar_cat.disabled=true; /* exclude the stateful room and steam */
        if(!avatar_cat_load(skins[i]) || !avatar_cat.gpu)rc=7;
        for(int j=-1;!rc && j<9;j++)rc=cat_pair(tty,skins[i],j,images);
        avatar_cat_close();
        if(cz_heap_check())rc=8;
    }
    cz_free(images);
    running=false;
    cz_tty_printf(tty,"catbench stage=%d\n",rc);
    return !!rc;
}
CZ_SHELL_CMD(catbench,"catbench [scene|reverse] - compare direct and GL cat meshes, offscreen",catbench);
#endif
