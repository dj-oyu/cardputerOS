/* Native Home. Only the weather and the premultiplied texture atlas live on SD. */
#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/shapo.h>
#include <cz/sprite.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <string.h>
#include "appkit.h"
#include "frame_loop.h"
#include "home_panel.h"
#include "companion.h"
#include "mini_term.h"
#include "mini_skin.h"

typedef struct { i16 x,y,angle; } mini_bone_t;
typedef struct { mini_bone_t bone[8]; u8 texture[8]; } mini_key_t;
typedef struct { int bone,w,h,dx,dy; } mini_part_t;
typedef struct {
    const mini_key_t *keys;
    int count,step,x,y,bones,parts,parent[8];
    mini_part_t part[8];
} mini_clip_t;
typedef struct { int offset,w,h; } mini_texture_t;
#include "mini_data.h"

enum { CLOUD = 188*130 };
static u16 sky[CLOUD];
static int cached_light;
static cz_shapo_rig_t *rig;
static struct {
    enum cz_sora_skin skin;
    bool loaded, motion, preview, on, busy, awaiting, unread;
    enum mini_mode pose;
    ak_frame_loop_t loop;
    unsigned count;
    u64 started,finished;
} mini;

static bool read_layer(void *dest, int offset, int count)
{
    cz_file_t *f;
    if (cz_open("/sd/zclaw/home.bin", CZ_O_RDONLY, &f)) return false;
    bool ok = cz_seek(f, 2*offset, CZ_SEEK_SET) == 2*offset &&
              cz_read(f, dest, 2*count) == 2*count;
    cz_close(f);
    return ok;
}

void companion_init(void)
{
    mini_term_init();
    cached_light=-1;
    memset(&mini,0,sizeof mini);
    u32 tag=0;
    mini.skin=cz_sora_skin();
    mini.loaded=mini.skin!=SKIN_B1 || (read_layer(&tag,4*CLOUD,2) && tag==MINI_TAG &&
        read_layer(pixels,4*CLOUD+2,sizeof pixels/2));
}

int companion_timeout(u64 now, int limit)
{
    limit=mini_term_timeout(now,limit);
    u64 next=mini.loop.next_ms;
    if (!next) return limit;
    return next<=now ? 0 : CZ_MIN(limit,(int)(next-now));
}

static void bubble(const char *s)
{
    u16 paper = CZ_RGB(255,250,241);
    cz_gfx_round_rect(138,68,96,52,7,NAVY,true);
    cz_gfx_round_rect(140,70,92,48,5,paper,true);
    for (int i=0; i<7; i++) cz_gfx_fill_rect(231,103+i,8-i,1,paper);
    const cz_font_t *font = &cz_font_8x16;
    for (int i=0; i<3 && *s; i++) {
        char row[64];
        size_t n = CZ_MIN(cz_gfx_text_fit_len(s,80,font),sizeof row-1);
        size_t stop = strcspn(s,"\n");
        n = CZ_MIN(n,stop);
        if (s[n] && i==2) n= CZ_MIN(n,cz_gfx_text_fit_len(s,65,font));
        else if (s[n] && s[n]!=' ' && n<stop) {
            size_t word=n;
            while (word && s[word-1]!=' ') word--;
            if (word) n=word;
        }
        memcpy(row,s,n);
        row[n]=0;
        s+=n;
        if (*s && i==2) strlcat(row,"...",sizeof row);
        cz_gfx_text(146,74+14*i,row,font,NAVY,paper);
        while (*s==' ' || *s=='\n') s++;
    }
}

static enum mini_mode mode(u64 now)
{
    const cz_sora_activity_t *a=&cz_sora_state()->activity;
    if (!mini.on) return MINI_SLEEP;
    if (a->count) {
        if (a->editing && (!a->finished || now<a->started+700)) return MINI_TYPE;
        u64 end=a->editing ? CZ_MAX(a->finished,a->started+700) : a->finished;
        if (a->result[(a->count-1)%CZ_SORA_LINES]==2 && now<end+1300) return MINI_WORRY;
        if (a->result[(a->count-1)%CZ_SORA_LINES]==1 && now<end+660) return MINI_NOD;
    }
    if (mini.busy) return MINI_THINK;
    return MINI_IDLE;
}

static void cursor(u64 now)
{
    if (mini.on && !(mini.preview && mini.count))
        cz_gfx_fill_rect(150,133,5,1,!mini.motion || (now/540)%2==0?ICE:CZ_RGB(10,18,42));
}

static void draw_mini(u64 now)
{
    enum mini_mode pose=mode(now);
    const mini_clip_t *clip=&clips[pose];
    if (pose!=mini.pose || !mini.loop.count) {
        mini.pose=pose;
        mini.loop=(ak_frame_loop_t){.start_ms=now,.count=clip->count,.step_ms=clip->step};
    }
    bool play=mini.motion && cz_pm_state()==CZ_PM_ACTIVE && clip->step && mini.loaded;
    u64 t=play?now-mini.loop.start_ms:0;
    unsigned step=play?clip->step:1;
    unsigned frame=ak_frame_sample(&mini.loop,now,play);
    // Rendering cadence is independent of the authored key interval.
    if (play) {
        unsigned period=pose==MINI_TYPE?80:pose==MINI_IDLE?160:120;
        mini.loop.next_ms=now+period-t%period;
    } else if (pose!=MINI_SLEEP) {
        frame=clip->count/2;
    }
    const mini_key_t *key=&clip->keys[frame],*next=&clip->keys[(frame+1)%clip->count];
    if (!mini.loaded) return;
    if (mini.skin!=SKIN_B1) {
        mini_skin_draw(&rig,mini.skin,t,pose==MINI_THINK,pose==MINI_TYPE,
                       pose==MINI_NOD,pose==MINI_WORRY,pose==MINI_SLEEP);
        return;
    }
    float rows[8*12];
    for (int i=0;i<clip->bones;i++) {
        float *r=rows+12*i;
        r[0]=clip->parent[i];
        for (int k=0;k<2;k++) {
            const mini_bone_t *b=&(k?next:key)->bone[i];
            r[1+3*k]=b->x/256.f;
            r[2+3*k]=b->y/256.f;
            r[3+3*k]=b->angle/4096.f;
        }
    }
    if (!cz_shapo_rig_pose(&rig,rows,clip->bones,(float)(t%step)/step)) return;
    cz_gfx_t *fb=cz_gfx();
    cz_rect_t area=cz_rect_xywh(238,64,82,88),clip_rect;
    if (!cz_rect_intersect(&clip_rect,&area,&fb->clip)) return;
    for (int i=0;i<clip->parts;i++) {
        const mini_part_t *p=&clip->part[i];
        const mini_texture_t *tex=&textures[key->texture[i]];
        const float *r=rows+12*p->bone+7;
        float a=r[2],b=r[3];
        int transform[]={0,0,(int)((clip->x+r[0])*16+a*p->dx-b*p->dy),
            (int)((clip->y-7+r[1])*16+b*p->dx+a*p->dy),p->w*16,p->h*16,
            CZ_CLAMP((int)(a*4096),-4096,4096),CZ_CLAMP((int)(b*4096),-4096,4096),0};
        cz_sprite_project(fb->fb,fb->width,clip_rect.x0,clip_rect.y0,clip_rect.x1,clip_rect.y1,
                          pixels+tex->offset,tex->w,tex->h,transform,0.f);
    }
    cz_gfx_invalidate(&clip_rect);
}

static void redraw_mini(void)
{
    cz_gfx_state_t saved;
    cz_gfx_save(&saved);
    cz_rect_t area=cz_rect_xywh(238,64,82,88);
    cz_gfx_set_clip(&area);
    if (cached_light>=0) cz_gfx_blit(132,22,188,130,sky);
    else cz_gfx_fill_rect(238,64,82,88,SKY);
    u64 now=cz_time_ms();
    mini_term_frame();
    draw_mini(now);
    bubble("");
    cz_gfx_restore(&saved);
    cursor(now);
}

void companion_draw(void)
{
    const cz_sora_state_t *s = cz_sora_state();
    bool on=cz_sora_enabled(), show=cz_setting_get_int("sora.preview",1);
    int h=21;
    if (ak_time_valid()) {
        ak_tm_t tm;
        ak_time_split(ak_local_time(),&tm);
        h=tm.hour;
    }
    int light=h<5||h>=18?3:h<10?0:h<16?1:2;
    mini.on=on;
    mini.busy=s->busy;
    mini.unread=s->unread;
    mini.awaiting=s->awaiting;
    mini.preview=show && on;
    mini.motion=cz_setting_get_int("sora.motion",1);
    if (light!=cached_light)
        cached_light=read_layer(sky,light*CLOUD,CLOUD)?light:-1;
    cz_gfx_fill_rect(132,0,188,152,SKY);
    if (cached_light>=0) cz_gfx_blit(132,22,188,130,sky);
    mini.count=s->activity.count;
    mini.started=s->activity.started;
    mini.finished=s->activity.finished;
    mini_term_sync(&s->activity,mini.preview,mini.motion);
    u64 now=cz_time_ms();
    mini_term_draw(now);
    cursor(now);
    draw_mini(now);
    bubble(!on?"お休み中":s->awaiting?"Tabで承認":s->busy?"考え中…":!show?(s->unread?"返事が届いたよ":"Tabで会話"):
           *s->reply?s->reply:"何を作ろう？");
    cz_gfx_text_right(311,153,!on?"停止":s->awaiting?"承認待ち":s->busy?"実行中":s->unread?"新着":"待機中",
                      &cz_font_8x16,s->unread||s->busy?CZ_RGB(255,202,78):ICE,NAVY);
}

bool companion_changed(void)
{
    const cz_sora_state_t *s=cz_sora_state();
    return mini.busy!=s->busy || mini.unread!=s->unread || mini.awaiting!=s->awaiting ||
        mini.count!=s->activity.count || mini.started!=s->activity.started ||
        mini.finished!=s->activity.finished;
}

bool companion_animate(void)
{
    bool scrolled=mini_term_animate();
    if (!mini.loop.next_ms || cz_time_ms()<mini.loop.next_ms) return scrolled;
    redraw_mini();
    return true;
}
#endif
