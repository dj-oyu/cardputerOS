/* Native Home. Only the weather and the premultiplied texture atlas live on SD. */
#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/crypto.h>
#include <cz/services.h>
#include <cz/shapo.h>
#include <cz/mesh.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <cz/lamp.h>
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

/* Reduce chat sprites two by two in the same arena used by avatar_sora. Keep the
 * dimensions before the texels for the shared mesh sampler. */
static bool mini_layers(const char *const *names,mini_texture_t *tex,int count)
{
    size_t offset=0,capacity=sizeof pixels/sizeof pixels[0];
    for(int i=0;i<count;i++) {
        if(offset>=capacity)return false;
        cz_file_t *file;
        u16 size[2];
        if(cz_open(names[i],CZ_O_RDONLY,&file))return false;
        bool ok=cz_read(file,size,4)==4;
        u32 *dst=pixels+(++offset);
        if(ok) {
            int w=size[0],h=size[1];
            ok=w>=2 && h>=2 && (unsigned)w*h<=capacity-offset &&
               cz_fsize(file)==4+4*w*h && cz_read(file,dst,4*w*h)==4*w*h;
        }
        cz_close(file);
        if(!ok)return false;
        int w=size[0],h=size[1];
        dst[-1]=(u32)(h/2)<<16 | (u32)(w/2);
        tex[i]=(mini_texture_t){offset,w/2,h/2};
        for(int j=0;j<h/2;j++)for(int k=0;k<w/2;k++) {
            const u32 *q=dst+2*(j*w+k);
            const u32 mask=0x00ff00ffu;
            u32 rb=(q[0]&mask)+(q[1]&mask)+(q[w]&mask)+(q[w+1]&mask);
            u32 ga=(q[0]>>8&mask)+(q[1]>>8&mask)+(q[w]>>8&mask)+(q[w+1]>>8&mask);
            dst[j*(w/2)+k]=((rb+0x20002)>>2&mask)|(((ga+0x20002)>>2&mask)<<8);
        }
        offset+=(w/2)*(h/2);
    }
    return true;
}

#include "mini_fox.h"
/* Smooth, periodic displacement in sixteenths. */
static int swell(unsigned phase)
{
    static const i8 wave[32]={0,3,6,9,11,13,15,16,16,16,15,13,11,9,6,3,
                              0,-3,-6,-9,-11,-13,-15,-16,-16,-16,-15,-13,-11,-9,-6,-3};
    return wave[phase&31];
}

enum { SKY_W=188, SKY_H=130, SKY_TOP=27, SKY_BOTTOM=99, CLOUD=SKY_W*SKY_H };
static u16 sky[CLOUD], sky_palette[256];
#include "mini_river.h"
#include "mini_sea.h"
#include "mini_jelly.h"
#include "mini_camp.h"
#include "mini_tv.h"

static int cached_light, camp_period, paper_period;
static cz_shapo_rig_t *rig;
static struct {
    enum cz_zclaw_skin skin;
    unsigned verification;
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

/* Agent replies: three rows show, longer text scrolls up line by line.
 * It plays once and rests at the top (no timer on an idle Home); while she
 * works it repeats. Fn+L / Fn+M (Page Up / Down) scroll by hand. */
#define PAPER CZ_RGB(255,250,241)
enum { SAY_X=145, SAY_Y=73, SAY_W=83, SAY_H=44, SAY_LINE=14, SAY_ROWS=3, SAY_MAX=160 };
static struct {
    char text[sizeof ((cz_zclaw_state_t *)0)->reply];
    struct { u16 at; u8 len; } line[SAY_MAX];
    int lines, y, goal;         /* pixels scrolled, and where this step ends */
    u64 next;                   /* time of the next step, 0 = at rest */
} say;

static void say_set(const char *s)
{
    strlcpy(say.text,s,sizeof say.text);
    say.lines=say.y=say.goal=0;
    for (const char *p=say.text; *p && say.lines<SAY_MAX; ) {
        size_t n = CZ_MIN(cz_gfx_text_fit_len(p,80,&cz_font_8x16),(size_t)80);
        size_t stop = strcspn(p,"\n");
        n = CZ_MIN(n,stop);
        if (p[n] && p[n]!=' ' && n<stop) {
            size_t word=n;
            while (word && p[word-1]!=' ') word--;
            if (word) n=word;
        }
        if (!n && *p!='\n') break;
        say.line[say.lines].at=(u16)(p-say.text);
        say.line[say.lines++].len=(u8)n;
        p+=n;
        while (*p==' ' || *p=='\n') p++;
    }
    say.next = say.lines>SAY_ROWS ? cz_time_ms()+1800 : 0;
}

static int say_end(void) { return CZ_MAX(0,say.lines-SAY_ROWS)*SAY_LINE; }

static bool animated_sky(void)
{
    return mini.skin==SKIN_CAT || mini.skin==SKIN_RABBIT || mini.skin==SKIN_FOX || mini.skin==SKIN_JELLY || mini.skin==SKIN_DENJIRO || mini.skin==SKIN_BON;
}

static bool short_bubble(void)
{
    return animated_sky() && !mini.busy && say.lines==1;
}

static void say_draw(void)
{
    int height=short_bubble()?16:SAY_H;
    cz_rect_t old, box=cz_rect_xywh(SAY_X,SAY_Y,SAY_W,height), clip;
    cz_gfx_get_clip(&old);
    if (!cz_rect_intersect(&clip,&old,&box)) return;
    cz_gfx_set_clip(&clip);
    cz_gfx_fill_rect(SAY_X,SAY_Y,SAY_W,height,PAPER);
    for (int i=say.y/SAY_LINE; i<say.lines && i*SAY_LINE-say.y<SAY_ROWS*SAY_LINE; i++)
        cz_gfx_text_n(SAY_X+1,SAY_Y+i*SAY_LINE-say.y,say.text+say.line[i].at,say.line[i].len,
                      &cz_font_8x16,NAVY,PAPER);
    if (say_end()) {
        int h=CZ_MAX(5,SAY_H*SAY_ROWS/say.lines);
        cz_gfx_fill_rect(SAY_X+SAY_W-2,SAY_Y+(SAY_H-h)*say.y/say_end(),2,h,SOFT);
    }
    cz_gfx_set_clip(&old);
}

/* One animation step. True when the text moved. */
static bool say_step(u64 now)
{
    if (!say.next || now<say.next) return false;
    if (say.y==say.goal && say.y==say_end()) {
        say.y=say.goal=0;
        say.next = now+1800;
        return true;
    }
    if (say.y==say.goal) say.goal+=SAY_LINE;
    say.y = cz_setting_get_int("zclaw.motion",1) ? say.y+2 : say.goal;
    say.next = now+(say.y<say.goal ? 40 : say.y==say_end() ? 2500 : 1300);
    return true;
}

bool companion_scroll(int dir)
{
    int y=CZ_CLAMP((say.y/SAY_LINE+dir)*SAY_LINE,0,say_end());
    say.next=0;                 /* the reader has taken over */
    if (y==say.y) return false;
    say.y=say.goal=y;
    say_draw();
    return true;
}

void companion_init(void)
{
    memset(&say,0,sizeof say);
    mini_term_init();
    cached_light=-1;
    memset(&mini,0,sizeof mini);
    u32 tag=0;
    mini.skin=cz_zclaw_skin();
    if (mini.skin==SKIN_FOX) fox_load();
    if (mini.skin==SKIN_JELLY) jelly_load();
    if (mini.skin==SKIN_BON) mini_fire_prepare(pixels,sizeof pixels);
    mini.loaded=mini.skin!=SKIN_SORA || (read_layer(&tag,4*CLOUD,2) && tag==MINI_TAG &&
        read_layer(pixels,4*CLOUD+2,sizeof pixels/2));
}

int companion_timeout(u64 now, int limit)
{
    if (mini.on && mini.verification==CZ_LAMP_PULSE)
        limit=CZ_MIN(limit,320-(int)(now%320));
    if (say.next) limit=CZ_MIN(limit,say.next>now?(int)(say.next-now):0);
    limit=mini_term_timeout(now,limit);
    u64 next=mini.loop.next_ms;
    if (!next) return limit;
    return next<=now ? 0 : CZ_MIN(limit,(int)(next-now));
}

static void bubble(const char *s)
{
    u16 paper = CZ_RGB(255,250,241);
    if (s && strcmp(say.text,s)) say_set(s);
    int trim=short_bubble()?28:0;
    cz_gfx_round_rect(138,68,96,52-trim,7,NAVY,true);
    cz_gfx_round_rect(140,70,92,48-trim,5,paper,true);
    for (int i=0; i<7; i++) cz_gfx_fill_rect(231,103-trim+i,8-i,1,paper);
    if (s) {
        say_step(cz_time_ms());
        say_draw();
    }
}

static enum mini_mode mode(u64 now)
{
    const cz_zclaw_activity_t *a=&cz_zclaw_state()->activity;
    if (!mini.on) return MINI_SLEEP;
    if (a->count) {
        if (a->editing && (!a->finished || now<a->started+700)) return MINI_TYPE;
        u64 end=a->editing ? CZ_MAX(a->finished,a->started+700) : a->finished;
        if (a->result[(a->count-1)%CZ_ZCLAW_LINES]==2 && now<end+1300) return MINI_WORRY;
        if (a->result[(a->count-1)%CZ_ZCLAW_LINES]==1 && now<end+660) return MINI_NOD;
    }
    if (mini.busy) return MINI_THINK;
    return MINI_IDLE;
}

static void cursor(u64 now)
{
    if (mini.on && !(mini.preview && mini.count))
        cz_gfx_fill_rect(150,133,5,1,!mini.motion || (now/540)%2==0?ICE:CZ_RGB(10,18,42));
}

typedef struct {
    const mini_clip_t *clip;
    const mini_key_t *key;
    const float *rows;
} mini_pose_t;

static void draw_parts(const cz_shapo_surface_t *fb,void *user)
{
    const mini_pose_t *pose=user;
    const mini_clip_t *clip=pose->clip;
    const mini_key_t *key=pose->key;
    const float *rows=pose->rows;
    cz_rect_t clip_rect=fb->clip;
    const int k=fb->scale;
    for (int i=0;i<clip->parts;i++) {
        const mini_part_t *p=&clip->part[i];
        const mini_texture_t *tex=&textures[key->texture[i]];
        const float *r=rows+12*p->bone+7;
        float a=r[2],b=r[3];
        int transform[]={0,0,(int)(k*((clip->x+r[0])*16+a*p->dx-b*p->dy)),
            (int)(k*((clip->y-7+r[1])*16+b*p->dx+a*p->dy)),k*p->w*16,k*p->h*16,
            CZ_CLAMP((int)(a*4096),-4096,4096),CZ_CLAMP((int)(b*4096),-4096,4096),0};
        cz_sprite_project(fb->pixels,fb->stride,clip_rect.x0,clip_rect.y0,clip_rect.x1,clip_rect.y1,
                          pixels+tex->offset,tex->w,tex->h,transform,0.f);
    }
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
    if (mini.skin==SKIN_FOX && fox_ready) {
        fox_draw(&rig,t,pose);
        return;
    }
    if (mini.skin==SKIN_JELLY && jelly_ready) {
        jelly_draw(&rig,play?now:0,pose);
        return;
    }
    if (mini.skin!=SKIN_SORA) {
        mini_skin_draw(&rig,mini.skin,mini.skin==SKIN_BON && play?now:t,pose==MINI_THINK,pose==MINI_TYPE,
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
    mini_pose_t data={clip,key,rows};
    cz_rect_t area=cz_rect_xywh(238,64,82,88);
    cz_shapo_raster(cz_shapo_screen(),&area,draw_parts,&data);
}

typedef struct { unsigned tick; bool initial; } sky_frame_t;

/* avatar_cat's dark tiled room. Only the reflection under the mask changes.
 * The entire moving strip fits inside redraw_mini's character clip. */
enum { CAT_FLOOR=89, CAT_LEFT=108, CAT_CENTER=145 };
static void cat_room(const cz_shapo_surface_t *dst,unsigned tick,bool initial)
{
    int pulse=swell(tick*2);
    for (int y=initial?0:CAT_FLOOR;y<(initial?SKY_H:SKY_BOTTOM);y++) {
        u16 *row=cz_shapo_row(dst,y);
        int depth=CZ_MAX(0,y-CAT_FLOOR);
        int pitch=24+depth;
        int gain=28+pulse/3+swell(y*7)/2;
        for (int x=initial?0:CAT_LEFT;x<SKY_W;x++) {
            int dx=x-CAT_CENTER,d=dx<0?-dx:dx;
            int grid=y<CAT_FLOOR ? (CAT_FLOOR-y)%17==0 || d%24==0 :
                depth==0 || depth==5 || depth==13 || d%pitch<=d/pitch;
            int dy=y<64?64-y:y-64;
            int warm=CZ_MAX(0,48-(d*d+dy*dy)/44);
            int r=10+warm,g=15+warm/3,b=29+warm/5;
            if (y>=CAT_FLOOR && y<SKY_BOTTOM) {
                int v=CZ_MAX(0,27-d-depth/2);
                int glint=CZ_MAX(0,5-(d>21?d-21:21-d));
                r+=v*gain/10+glint*13;
                g+=v*gain/13+glint*3;
                b+=v*gain/25;
            }
            row[x]=grid?CZ_RGB(r/2,g/2,b/2):CZ_RGB(r,g,b);
        }
    }
}

static void paint_sky(const cz_shapo_surface_t *dst,void *user)
{
    const sky_frame_t *frame=user;
    if (mini.skin==SKIN_CAT) {
        cat_room(dst,frame->tick,frame->initial);
    } else if (mini.skin==SKIN_RABBIT) {
        static const u16 paper[]={CZ_RGB(227,246,255),CZ_RGB(218,244,255),
                                  CZ_RGB(255,235,212),CZ_RGB(198,212,252)};
        for (int y=0;y<SKY_H;y++) {
            u16 *row=cz_shapo_row(dst,y);
            for (int x=0;x<SKY_W;x++) {
                bool dot=y%5==0 && (x+y)%10==0 && (x<115-y/3 || x>154+y/4);
                row[x]=dot?CZ_RGB(8,37,189):paper[paper_period];
            }
        }
    } else if (mini.skin==SKIN_FOX) {
        if (frame->initial) river_paint(dst);
        river_light(dst,frame->tick);
    } else if (mini.skin==SKIN_BON)
        camp_scene(dst,frame->tick,camp_period,frame->initial);
    else if (mini.skin==SKIN_DENJIRO)
        tv_frame(dst,frame->tick,frame->initial);
    else sea_frame(dst,frame->tick,frame->initial);
}

/* Only the launcher owns sky. Return the wrap slot before switching apps. */
static bool update_sky(u64 now)
{
    static unsigned last;
    sky_frame_t frame={mini.motion?(unsigned)(now/160):0,cached_light<0};
    if (!frame.initial && (mini.skin==SKIN_RABBIT || frame.tick==last || !mini.motion || cz_pm_state()!=CZ_PM_ACTIVE))
        return false;
    cz_shapo_t *surface=cz_shapo_wrap(sky,SKY_W,SKY_H);
    if (!surface) return false;
    cz_rect_t rect=mini.skin==SKIN_FOX?
        cz_rect_xywh(MOON_X-HALF_STRIP,RIVER_Y,2*HALF_STRIP+1,RIVER_END-RIVER_Y):
        cz_rect_xywh(0,SKY_TOP,SKY_W,SKY_BOTTOM-SKY_TOP);
    if (mini.skin==SKIN_CAT)
        rect=cz_rect_xywh(CAT_LEFT,CAT_FLOOR,SKY_W-CAT_LEFT,SKY_BOTTOM-CAT_FLOOR);
    bool painted=cz_shapo_raster(surface,frame.initial?NULL:&rect,paint_sky,&frame);
    cz_shapo_unwrap(surface);
    if (painted) {
        last=frame.tick;
        cached_light=4;
    }
    return painted;
}

static void blit_sky(void)
{
    cz_shapo_blit(cz_shapo_screen(),132,22,sky,SKY_W,SKY_H,NULL);
}

static void sky_strip(int x,int y,int w,int h)
{
    cz_rect_t strip=cz_rect_xywh(x,y,w,h);
    cz_gfx_set_clip(&strip);
    blit_sky();
}

static void redraw_mini(void)
{
    cz_gfx_state_t saved;
    cz_gfx_save(&saved);
    u64 now=cz_time_ms();
    if (mini.skin==SKIN_CAT) update_sky(now);
    if (mini.skin==SKIN_FOX && update_sky(now)) {
        // The rest of the reflection is restored by the character blit below.
        int left=short_bubble()?132+MOON_X-HALF_STRIP:234;
        sky_strip(left,22+RIVER_Y,238-left,RIVER_END-RIVER_Y);
    }
    if ((mini.skin==SKIN_JELLY || mini.skin==SKIN_DENJIRO || mini.skin==SKIN_BON) && update_sky(now)) {
        // Leave the message text intact. The character pass restores its tail.
        sky_strip(132,49,188,15);
        sky_strip(132,64,106,4);
        sky_strip(132,68,6,53);
        sky_strip(234,68,4,53);
        if (short_bubble()) sky_strip(138,92,96,29);
    }
    int top=mini.skin==SKIN_RABBIT || mini.skin==SKIN_FOX || mini.skin==SKIN_JELLY?49:64;
    cz_rect_t area=cz_rect_xywh(238,top,82,152-top);
    cz_gfx_set_clip(&area);
    if (cached_light>=0) blit_sky();
    else cz_gfx_fill_rect(238,top,82,152-top,SKY);
    mini_term_frame();
    draw_mini(now);
    // Animated backgrounds also restore the four columns under the tail.
    if (animated_sky()) {
        cz_rect_t tail=cz_rect_xywh(234,68,5,52);
        cz_gfx_set_clip(&tail);
    }
    bubble(NULL);
    cz_gfx_restore(&saved);
    cursor(now);
    if (mini.on) cz_lamp_draw(304,51,mini.verification,now);
}

void companion_draw(void)
{
    const cz_zclaw_state_t *s = cz_zclaw_state();
    bool on=cz_zclaw_enabled(), show=cz_setting_get_int("zclaw.preview",1);
    int h=21;
    if (ak_time_valid()) {
        ak_tm_t tm;
        ak_time_split(ak_local_time(),&tm);
        h=tm.hour;
    }
    u64 now=cz_time_ms();
    int light=h<5||h>=18?3:h<10?0:h<16?1:2;
    mini.on=on;
    mini.busy=s->busy;
    mini.verification=s->verification;
    mini.unread=s->unread;
    mini.awaiting=s->awaiting;
    mini.preview=show && on;
    mini.motion=cz_setting_get_int("zclaw.motion",1);
    if (animated_sky()) {
        if (mini.skin==SKIN_RABBIT && paper_period!=light) {
            paper_period=light;
            cached_light=-1;
        }
        if (mini.skin==SKIN_BON && camp_period!=light) {
            camp_period=light;
            cached_light=-1;
        }
        update_sky(now);
    } else if (light!=cached_light)
        cached_light=read_layer(sky,light*CLOUD,CLOUD)?light:-1;
    cz_gfx_fill_rect(132,0,188,152,SKY);
    if (cached_light>=0) blit_sky();
    mini.count=s->activity.count;
    mini.started=s->activity.started;
    mini.finished=s->activity.finished;
    mini_term_sync(&s->activity,mini.preview,mini.motion);
    mini_term_draw(now);
    cursor(now);
    draw_mini(now);
    bubble(!on?"お休み中":s->awaiting?"Tabで承認":s->busy?(show&&*s->live?s->live:"考え中…"):!show?(s->unread?"返事が届いたよ":"Tabで会話"):
           *s->reply?s->reply:"何を作ろう？");
    if (on) cz_lamp_draw(304,51,mini.verification,now);
    cz_gfx_text_right(311,153,!on?"停止":s->awaiting?"承認待ち":s->busy?"実行中":s->unread?"新着":"待機中",
                      &cz_font_8x16,s->unread||s->busy?CZ_RGB(255,202,78):ICE,NAVY);
}

bool companion_changed(void)
{
    const cz_zclaw_state_t *s=cz_zclaw_state();
    return mini.verification!=s->verification || mini.busy!=s->busy || mini.unread!=s->unread || mini.awaiting!=s->awaiting ||
        mini.count!=s->activity.count || mini.started!=s->activity.started ||
        mini.finished!=s->activity.finished;
}

bool companion_animate(void)
{
    bool scrolled=mini_term_animate();
    const char *live=cz_zclaw_state()->live;
    if (mini.busy && mini.preview && !mini.awaiting && strcmp(say.text,*live?live:"考え中…")) {
        say_set(*live?live:"考え中…");
        say_draw();
        scrolled=true;
    } else if (say_step(cz_time_ms())) {
        say_draw();
        scrolled=true;
    }
    if (!mini.loop.next_ms || cz_time_ms()<mini.loop.next_ms) {
        if (mini.on && mini.verification==CZ_LAMP_PULSE) {
            cz_lamp_draw(304,51,mini.verification,cz_time_ms());
            return true;
        }
        return scrolled;
    }
    redraw_mini();
    return true;
}
#endif
