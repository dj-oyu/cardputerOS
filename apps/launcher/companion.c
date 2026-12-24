/* Native Sora widget. Only a pose change reads the next frame pair. */
#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <string.h>
#include "appkit.h"
#include "frame_loop.h"
#include "home_panel.h"
#include "companion.h"

static ak_frame_loop_t motion;
/* home.bin: four 188x130 skies then two frames each of four 88x78 poses.
 * Cache only the active layers. Missing SD data still leaves a usable Home. */
enum { CLOUD = 188*130, MINI = 88*78 };
static u16 sky[CLOUD], poses[2*MINI];
static int cached_light, cached_pose;

static bool read_layer(u16 *dest, int offset, int count)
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
    cached_light=cached_pose=-1;
    motion=(ak_frame_loop_t){0};
}

int companion_timeout(u64 now, int limit)
{
    if (!motion.next_ms) return limit;
    return motion.next_ms<=now ? 0 : CZ_MIN(limit,(int)(motion.next_ms-now));
}

static void bubble(const char *s)
{
    u16 paper = CZ_RGB(255,250,241);
    cz_gfx_round_rect(138,75,96,52,7,NAVY,true);
    cz_gfx_round_rect(140,77,92,48,5,paper,true);
    for (int i=0; i<7; i++) cz_gfx_fill_rect(231,110+i,8-i,1,paper);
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
        cz_gfx_text(146,81+14*i,row,font,NAVY,paper);
        while (*s==' ' || *s=='\n') s++;
    }
}

static int mini_pose(void)
{
    const cz_sora_state_t *s=cz_sora_state();
    return !cz_sora_enabled()?3:s->busy?1:s->unread?2:0;
}

static void draw_mini(void)
{
    unsigned frame=ak_frame_sample(&motion,cz_time_ms(),cz_pm_state()==CZ_PM_ACTIVE);
    if (cached_pose>=0) cz_gfx_blit_key(231,73,88,78,poses+frame*MINI,0xf81f);
}

static void redraw_mini(void)
{
    cz_gfx_state_t saved;
    cz_gfx_save(&saved);
    cz_rect_t area=cz_rect_xywh(231,73,88,78);
    cz_gfx_set_clip(&area);
    if (cached_light>=0) cz_gfx_blit(132,22,188,130,sky);
    else cz_gfx_fill_rect(231,73,88,78,SKY);
    draw_mini();
    bubble(""); /* Only the bubble edge and tail intersect this clip. */
    cz_gfx_restore(&saved);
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
    int pose=mini_pose();
    if (light!=cached_light)
        cached_light=read_layer(sky,light*CLOUD,CLOUD)?light:-1;
    if (pose!=cached_pose) {
        cached_pose=read_layer(poses,4*CLOUD+pose*2*MINI,2*MINI)?pose:-1;
        static const unsigned steps[]={650,325,500,0};
        motion=(ak_frame_loop_t){.start_ms=cz_time_ms(), .count=2,
            .step_ms=cached_pose>=0 && cz_setting_get_int("sora.motion",1)?steps[pose]:0};
    }
    cz_gfx_fill_rect(132,0,188,152,SKY);
    if (cached_light>=0) cz_gfx_blit(132,22,188,130,sky);
    draw_mini();
    bubble(!on?"お休み中":s->awaiting?"Tabで承認":s->busy?"考え中…":!show?(s->unread?"返事が届いたよ":"Tabで会話"):
           *s->reply?s->reply:"何を作ろう？");
    cz_gfx_text_right(311,153,!on?"停止":s->awaiting?"承認待ち":s->busy?"実行中":s->unread?"新着":"待機中",
                      &cz_font_8x16,s->unread||s->busy?CZ_RGB(255,202,78):ICE,NAVY);
}

bool companion_changed(void)
{
    return cached_pose>=0 && cached_pose!=mini_pose();
}

bool companion_animate(void)
{
    if (motion.next_ms) {
        if (cz_time_ms()<motion.next_ms) return false;
    } else if (!motion.step_ms || cz_pm_state()!=CZ_PM_ACTIVE) return false;
    redraw_mini();
    return true;
}
#endif
