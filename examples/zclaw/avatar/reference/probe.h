/* Test-only replay for the private Companion guest, inserted into a COPY of
 * animation.h. No JS pointers survive a call. Capture costs are deliberately
 * outside the native raster timing. */
typedef struct {
    int p[9], first, end;
    const void *data, *tiles;
} recorded_t;

static struct {
    recorded_t cmd[3072];
    int count, failed, pose, baseline;
    u32 payload[128*1024];
    size_t used;
    u16 work[304*154], front[304*154];
} probe;

extern int reference_frame(int,int,void *,void (*)(void *,u16 *,int,int),u16 *,u16 *);
extern int reference_examples(u16 *,int);

static const void *snapshot(const void *in,size_t n)
{
    size_t words=(n+3)/4;
    if (words>sizeof(probe.payload)/4-probe.used) {probe.failed=1;return NULL;}
    u32 *p=probe.payload+probe.used;
    memcpy(p,in,n);
    probe.used+=words;
    return p;
}

static recorded_t *record_op(const int *p)
{
    if (probe.count>=(int)(sizeof(probe.cmd)/sizeof(probe.cmd[0]))) {probe.failed=1;return NULL;}
    recorded_t *op=probe.cmd+probe.count++;
    memcpy(op->p,p,sizeof(op->p));
    op->first=0;op->end=154;
    op->data=op->tiles=NULL;
    const int y=p[3];
    switch (p[0]) {
    case 4: case 7: case 11: case 15: op->first=y;op->end=y+p[5];break;
    case 5: op->first=y-p[4]-1;op->end=y+p[4]+2;break;
    case 6: op->first=CZ_MIN(y,p[5])-1;op->end=CZ_MAX(y,p[5])+2;break;
    case 13: op->first=y/4096-p[5]-2;op->end=y/4096+p[5]+3;break;
    case 9: case 14: case 16: case 17: break;
    default: probe.failed=1;
    }
    return op;
}

static void replay(void *user,u16 *pixels,int origin,int height)
{
    animation_t *a=user;
    layer_t dst={cz_shapo_wrap(pixels,304,height),pixels,304,height}, *l=&dst;
    if (!dst.ctx) {probe.failed=1;return;}
    for(int k0=0;k0<probe.count;k0++){
        const recorded_t *cmd=probe.cmd+k0;
        if (cmd->end<=origin||cmd->first>=origin+height) continue;
        int p[9];
        memcpy(p,cmd->p,sizeof(p));
        int op=p[0];
        p[3]-=origin*(op==13?4096:(op==9||op==16)?16:1);
        if(op==16){p[5]-=origin*16;p[7]-=origin*16;}
        if(op==6||op==14)p[5]-=origin;
        if(op==14)p[7]-=origin;
        int x=p[2],y=p[3],u=p[4],v=p[5];
        cz_rect_t r={0};
        switch(op){
        /* REPLAY_CASES */
        default: probe.failed=1;
        }
        (void)r;
    }
    cz_shapo_unwrap(dst.ctx);
}

static void compare_frame(animation_t *a)
{
    static int frame;
    if (!probe.pose||frame>=68) return;
    CZ_LOGI("strip","paint=%d",(int)(cz_time_us()-a->paint_start));
    if (probe.failed||a->layer[0].w!=304||a->layer[0].h!=154) {
        CZ_LOGI("strip","ERROR count=%d",probe.count);
        return;
    }
    static const int rows[]={0,0,4,8,16,32,64};
    static const int counts[]={0,0,4,4,4,4,2};
    if (!frame) {
        int examples=reference_examples(probe.front,304);
        CZ_LOGI("strip","examples=%d",examples);
    }
    int elapsed[7];
    for(int n=0;n<7;n++){
        int i=(n+frame)%7;
        probe.baseline=i==0;
        u64 start=cz_time_us();
        int ok=reference_frame(rows[i],counts[i],a,replay,probe.work,probe.front);
        elapsed[i]=(int)(cz_time_us()-start);
        if(!ok||probe.failed||memcmp(probe.front,a->layer[0].pixels,sizeof(probe.front))){
            int diff=0;
            for(int j=0;j<304*154;j++)diff+=probe.front[j]!=a->layer[0].pixels[j];
            CZ_LOGI("strip","ERROR frame=%d rows=%d diff=%d",frame,rows[i],diff);
        }
    }
    CZ_LOGI("strip","n=%d cmds=%d us=%d,%d,%d,%d,%d,%d,%d",frame,probe.count,
        elapsed[0],elapsed[1],elapsed[2],elapsed[3],elapsed[4],elapsed[5],elapsed[6]);
    frame++;
}
