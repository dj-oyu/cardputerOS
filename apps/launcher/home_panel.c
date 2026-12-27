/* Split home layout. Status samples belong to the launcher. */
#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include "meters.h"
#include <cz/services.h>
#include <cz/zclaw.h>
#include <stdio.h>
#include <string.h>
#include "appkit.h"
#include "home_panel.h"
#include "companion.h"

enum { NET_WIDTH = 80, STEP_MS = 325, HOLD_MS = 1300 };
static struct {
    char text[64];
    const cz_font_t *font;
    size_t offset, visible;
    bool overflow;
    u64 next;
} network;

/* Keep the endpoints readable. A full panel repaint (clock, status or
 * companion change) must not restart a long label every few seconds. */
static bool draw_network(const home_status_t *st, bool refresh)
{
    const char *label = st->net_on ? st->net : "";
    u64 now = cz_time_ms();
    bool active = cz_pm_state() == CZ_PM_ACTIVE;
    if (refresh && strcmp(network.text, label)) {
        strlcpy(network.text, label, sizeof network.text);
        network.font = SMALL;
        const char *p = network.text;
        while (*p) {
            if (!cz_font_has(SMALL, cz_utf8_next(&p))) {
                network.font = &cz_font_8x16;
                break;
            }
        }
        network.offset = network.next = 0;
        network.visible = cz_gfx_text_fit_len(network.text, NET_WIDTH, network.font);
        network.overflow = network.text[network.visible] != 0;
    }
    bool due = network.next && now >= network.next;
    if (!refresh && (!network.overflow || (!due && (network.next || !active)))) return false;
    if (!st->net_on) {
        cz_gfx_text(145,30,"未接続",&cz_font_8x16,SOFT,SKY);
        return true;
    }
    const char *start = network.text + network.offset;
    if (!active) {
        start = network.text;
        network.next = 0;
    } else if (due) {
        if (start[network.visible])
            cz_utf8_next(&start);
        else
            start = network.text;
        network.next = 0;
    }
    if (start != network.text + network.offset) {
        network.offset = (size_t)(start - network.text);
        network.visible = cz_gfx_text_fit_len(start, NET_WIDTH, network.font);
    }
    if (active && !network.next && network.overflow)
        network.next = now + (network.offset && start[network.visible] ? STEP_MS : HOLD_MS);
    int y = network.font == SMALL ? 34 : 30;
    cz_gfx_fill_rect(145,y,NET_WIDTH,network.font->height,SKY);
    cz_gfx_text_n(145,y,start,network.visible,network.font,ICE,SKY);
    return true;
}

void home_panel_init(void)
{
    memset(&network, 0, sizeof network);
    network.font = SMALL;
    companion_init();
    meters_init();
}

int home_panel_timeout(u64 now, int limit)
{
    if (network.next)
        limit = network.next <= now ? 0 : CZ_MIN(limit, (int)(network.next - now));
    return meters_timeout(now, companion_timeout(now, limit));
}

bool home_panel_update(const home_status_t *st, bool refresh)
{
    if (!refresh && !companion_changed()) {
        bool changed = draw_network(st, false);
        changed |= meters_update(false);
        return companion_animate() || changed;
    }
    cz_gfx_fill_rect(0,152,320,18,NAVY);
    cz_gfx_text(8,153,"Enter で開く",&cz_font_8x16,SOFT,NAVY);
    char buf[64], clock[24];
    snprintf(buf,sizeof buf,"Tab %sと会話",cz_zclaw_name(cz_zclaw_skin()));
    cz_gfx_text(139,153,buf,&cz_font_8x16,ICE,NAVY);
    companion_draw();
    snprintf(clock,sizeof clock,"%s%s%s%s",st->clock,*st->secs?":":"",st->secs,st->ampm);
    if (ak_time_valid()) {
        ak_tm_t tm;
        ak_time_split(ak_local_time(),&tm);
        snprintf(buf,sizeof buf,"%02d/%02d %.3s %s",tm.mon,tm.mday,st->date1,clock);
        if (cz_gfx_text_width(buf,SMALL)>108)
            snprintf(buf,sizeof buf,"%02d/%02d %s",tm.mon,tm.mday,clock);
    } else strcpy(buf,"Clock not set");
    cz_gfx_text(139,7,buf,SMALL,CZ_WHITE,SKY);
    ak_draw_bars(248,5,CZ_MAX(0,st->bars),ICE,NAVY);
    ak_draw_battery(268,5,st->bat_pct,st->bat_chg,CZ_WHITE,NAVY);
    if (st->bat_pct>=0) {
        snprintf(buf,sizeof buf,"%d%%",st->bat_pct);
        cz_gfx_text_right(316,7,buf,SMALL,CZ_WHITE,SKY);
    }
    cz_gfx_round_rect(138,27,176,22,5,SKY,true);
    draw_network(st, true);
    meters_update(true);
    return true;
}
#endif
