# gui: graphics, fonts, UI framework

Owner: gui agent. Paths: `gui/gfx/**`, `gui/ui/**`, `include/cz/gfx.h`, `include/cz/ui.h`,
`tests/host/gui/**`.

## What it is

| Part | Files | Summary |
|---|---|---|
| gfx | `gui/gfx/gfx.c` | Static 320x170 RGB565 frame buffer. Primitives clip to the clip rectangle and add their clipped bounding box to the dirty rectangle. `cz_gfx_present()` sends the union in **one** `cz_display_flush()`. Nothing is flushed while the display is off (the damage is kept). Overlays are composited into a second buffer at present time, so they never damage the app's pixels. Off-screen surfaces, save/restore, scroll, alpha. |
| text | `gui/gfx/text.c` | UTF-8 (uses libc `cz/utf8.h`), glyph lookup (dense range, sorted sparse table, fallback font chain), a box for missing glyphs, zero-width marks skipped, NFD composition (Latin accents, kana dakuten: macOS file names), ellipsis fitting, word wrap (spaces or CJK). |
| fonts | `gui/gfx/fonts/*.c` (generated) | `cz_font_5x7` (X11 5x7, PD), `cz_font_6x8` (X11 6x9 cropped, PD, plus generated box drawing, blocks, braille and DEC scan lines that tile), `cz_font_8x16` (the UI font: ProggyClean, MIT, 7 px advance in 16 rows despite the name; Latin-1, curly quotes, dashes, ellipsis, macron vowels), `cz_font_spleen16` (Spleen 8x16, BSD-2: everything else it has, Greek, Cyrillic, arrows, …), the fallback of 8x16, and `cz_font_ja12` (X11 12x13ja, PD: kana, CJK punctuation, fullwidth, 2965 JIS level-1 kanji), the fallback of Spleen. Regenerate with `python3 gui/gfx/tools/genfonts.py` (downloads and checks the SHA-256 of the sources). About 130 KB of rodata, 91 KB of it Japanese. |
| ui manager | `gui/ui/ui.c` | App registry (`.cz_app.*`). Started at `CZ_INIT_APP` if a display exists. Threads: `ui` (lifecycle, status, overlays), `uiinput` (global keys, routing), one `app:<id>` per app (64 KB stack). HOME (`CZ_KEY_HOME` = Fn+K, or Fn+Esc; apps with `CZ_APP_F_RAW_HOME` get Fn+K themselves) sends `QUIT`, waits up to 3 s (else warns and detaches the app), then starts `launcher`, or a built-in fallback menu if that app is missing or keeps crashing. Hotkeys: brightness ±10 (min 10) and volume ±5 / mute show an OSD and save `display.brightness`, `audio.volume`, `audio.unmute_volume`. |
| status bar | `gui/ui/statusbar.c` | 12 px: title, keyboard layer tags (SHIFT/CAPS/SYM/FN), unread-notification dot, play/pause, BT, wired LAN icon (while the default route is a wired interface with link and address, `cz_net_info().wired`), WiFi bars (+ signal in dBm with `ui.status_rssi`), battery % + icon (charging bolt; + voltage with `ui.status_volts`, rounded to 10 mV), clock (`time.tz_min`, `time.24h`, `time.seconds`). The dBm and the voltage come from the same `cz_wifi_status` / `cz_battery_get` polls as the bars and the percentage (CYW43 refreshes its RSSI at most every 5 s), so they add no wakeups. Polled every 1 s but redrawn only when a value changed; while it shows seconds the manager re-arms the poll just after each wall-clock second (`ui_status_align_ms`, `cz_wallclock_us`). The poll stops while the display sleeps (PM listener). |
| overlays | `gui/ui/overlay.c` | Toast (bottom pill), OSD level bar, notification banner (top), and a notification list with an unread count. |
| widgets | `gui/ui/widgets.c` | Modal menu (popup list, scrollbar, type-ahead, optional values), line input (UTF-8, cursor, scrolling, password mask, Tab reveals), confirm, message, progress. They save the app area, dim it and restore it on close: **apps do not redraw after a dialog**. |
| shell | `gui/ui/ui_cmd.c` | `app [list]`, `app <id>`, `app home`, `app toast TEXT`, `app notify TITLE TEXT` (for tests/scripts); `screenshot [FILE]` writes the frame buffer as a 16-bit BMP (RGB565 bit fields, top-down; default `/sd/screenshot.bmp`), which `tools/czterm.py shot` fetches from the real device. |
| theme | `gui/ui/theme.c` | Dark (default) and high contrast; 8 accent colours. Settings `ui.theme` and `ui.accent`. |
| demo | `gui/ui/selftest_gui.c` | `-D CZ_SELFTEST_GUI`: hidden app `guidemo` (primitives, fonts, widgets, idle check). |

## API cheat sheet for app writers

```c
#include <cz/ui.h>     /* pulls in gfx.h, keys.h */

static void my_main(void *arg)
{
    const cz_theme_t *t = cz_theme();
    int y0 = cz_ui_app_y();                 /* 12, or 0 for CZ_APP_F_FULLSCREEN */
    cz_ui_set_tick(500);                    /* optional CZ_UI_EV_TICK; paused while the display is off */
    bool dirty = true;
    for (;;) {
        if (dirty) {
            cz_gfx_clear(t->bg);            /* clears the app area only (the status bar is protected) */
            cz_gfx_text(8, y0 + 8, "Hello", &cz_font_8x16, t->fg, t->bg);
            cz_gfx_present();               /* ONE flush of everything you drew */
            dirty = false;
        }
        cz_ui_event_t ev;
        switch (cz_ui_get_event(&ev, -1)) {
        case CZ_UI_EV_QUIT:   return;       /* HOME pressed / another app launched: return quickly */
        case CZ_UI_EV_REDRAW: dirty = true; break;   /* display woke, theme changed */
        case CZ_UI_EV_TICK:   /* update a clock or progress */ break;
        case CZ_UI_EV_KEY:
            if (!cz_ui_key_down(&ev) || cz_key_is_modifier(ev.key.code)) break;  /* ignore releases */
            if (ev.key.code == CZ_KEY_ESC) return;                               /* back to launcher */
            if (ev.key.ch >= 0x20) { /* typed character: ev.key.ch (Unicode) */ }
            break;
        }
    }
}
CZ_APP(myapp, .title = "My App", .glyph = 'M', .color = CZ_RGB(40, 160, 255),
       .main = my_main, .order = 50);
```

| Task | Call |
|---|---|
| Fonts | `cz_font_5x7` (status), `cz_font_6x8` (terminal, 53x21), `cz_font_8x16` (UI: ProggyClean, 7 px wide, 16 rows; other scripts through Spleen 8x16, Japanese through `cz_font_ja12`). Measure text with `cz_gfx_text_width`, never by counting 8 px per character |
| Text | `cz_gfx_text(x,y,s,f,fg,bg)` (bg == fg: transparent), `_width`, `_right`, `_center(y,…)` (centred in the clip), `_fit(x,y,s,max_w,…)` (ellipsis), `_box(&rect,s,f,fg,bg,align,line_h,draw)` (wrapped), `_n` / `_width_n` (byte prefix), `cz_gfx_glyph` (one cell) |
| Shapes | `pixel hline vline line line_w rect fill_rect round_rect circle fill_gradient fill_rect_alpha`. `round_rect` and `circle` are anti-aliased: their edge pixels blend with what is already drawn, so clear the background before drawing one again in the same place |
| Images | `blit` (RGB565), `blit_key` (colour key, e.g. 0xF81F), `bitmap1` (1 bpp, MSB first, rows padded to bytes), `alpha_mask` (8-bit) |
| Clip | `cz_gfx_set_clip(&r)`; `NULL` = the whole app area. `cz_gfx_save/restore` around temporary changes. |
| Off-screen | `cz_gfx_surface_init(&s, buf, w, h); cz_gfx_set_target(&s); … cz_gfx_set_target(NULL); cz_gfx_blit(…)` |
| Terminal scrolling | `cz_gfx_scroll(x, y, w, h, dy, fill)` (memmove) |
| Dialogs | `cz_ui_menu(title, items, n, initial)` → index or -1; `cz_ui_menu_ex(…, values, …)`; `cz_ui_input(title, prompt, buf, len, password)` → length or -1; `cz_ui_confirm` → bool; `cz_ui_message`; `cz_ui_progress(title, msg, pct /* <0: busy */)` then `cz_ui_progress_done()` |
| Notices | `cz_ui_toast(msg, ms)`, `cz_ui_osd(label, pct, ms)`, `cz_ui_notify(title, msg)` (banner + list: `cz_ui_notifications()`, `_unread()`, `_clear()`). Callable from any thread (not from IRQs). |
| Apps | `cz_app_launch(id, arg)` (asynchronous: you then get QUIT), `cz_ui_home()`, `cz_app_count/get/find`, `cz_ui_foreground()` |
| App flags | `CZ_APP_F_HIDDEN` (not in launcher), `CZ_APP_F_FULLSCREEN` (no status bar), `CZ_APP_F_BACKGROUND_TICK` (ticks while the screen is off), `CZ_APP_F_RAW_HOME` (Fn+K = `CZ_KEY_HOME` with `CZ_MOD_FN` is delivered as a normal key; Fn+Esc and a HOME key without Fn still go home; set by terminal and ssh), `CZ_APP_F_TEXT_INPUT` (the app types text all the time: no arrows without Fn; set by terminal and python) |
| Arrows without Fn | While the foreground app takes no text, the UI turns F Z X C (no Shift/Ctrl/Alt/Sym/Fn) into Up Left Down Right, `ch` 0; Aa + key gives the letter. Decided at the press, repeats and release follow it. `cz_ui_set_text_input(true)` while an app reads text (returns the previous state; `cz_ui_input()` and the ssh session do it), `cz_ui_nav_keys_active()`. Setting `input.nav_keys` (default 1) |
| Misc | `cz_ui_set_title`, `cz_ui_set_fullscreen(bool)`, `cz_ui_should_quit()` (poll it in long loops), `cz_ui_request_redraw()`, `cz_ui_request_tick()` (one `CZ_UI_EV_TICK` to the foreground app: something changed, draw the difference), `cz_ui_inject_key()` |
| Theme | `cz_theme()` → bg fg accent dim sel_bg sel_fg bar_bg bar_fg warn panel border ok; `cz_theme_select(CZ_THEME_DARK/CONTRAST)`, `cz_theme_set_accent(i)`, `cz_theme_accent(i)`, `cz_theme_accent_name(i)` |

Widget keys: Up/Down (wrap), PgUp/PgDn and Left/Right page, End, a letter jumps to the next
item starting with it, Enter/Space select, Esc/Backspace cancel. Input: Left/Right,
Up/Ctrl-A start, Down/End/Ctrl-E end, Backspace, Delete, Ctrl-U/K/W, Tab shows the password.

Rules: draw only from your app thread. Return from `main()` promptly on QUIT (3 s limit).
Ticks and flushes stop while the display is off. You get REDRAW on wake. Widgets ignore
RELEASE events and modifier keys.

An app does not have to be in the kernel: the same code can be a user app on the SD card, see
[appmod.md](appmod.md).

## Tests

```sh
tests/host/gui/run.sh        # host: 115 checks (clipping, dirty/present merging, display-off,
                             # overlay compositing, shapes, blits, scroll, targets, text, wrap, blend); ASan+UBSan
tests/host/gui/emu_demo.sh   # builds -D CZ_SELFTEST_GUI into build/gui-demo, runs every widget in QEMU,
                             # screenshots to build/gui/demo/*.png, checks results, HOME during a dialog
```
Results: host 151/151. Emulator demo PASS, `idle 5 s: 0 flushes, CPU idle 99%`.
HOME during an open menu: the app exits in under 1 s.
Normal build: launcher (apps) and terminal (term) start, HOME, OSD, display sleep/wake
(power button) and the fallback launcher (`--skip apps/launcher`) were checked with
`python3 tools/emu/czrun.py` screenshots.

## Pictures past the frame buffer

`cz_gfx_direct(px)` shows a complete 320x170 picture that is already in DMA memory, without copying or comparing it (`cz_display_show()`). Draw the next one into
a second buffer. It is refused while an overlay is up, the display is off, or in the emulator: then call `cz_gfx_direct_end()`, blit and present. That call, which is
also due before drawing anything else, puts the last picture into the frame buffer; an overlay that comes up and `screenshot` do it themselves.

## Limitations / TODO

* One dirty bounding box per present: a change at the top and one at the bottom flush the
  band between them (a full frame is about 15 ms at 60 MHz SPI, acceptable).
* `cz_font_6x8` has no CJK (the terminal shows a box for wide characters). Japanese exists
  only through `cz_font_8x16`; JIS level-2 kanji, Hangul and emoji show as boxes.
* 6x8 accented capitals merge the accent into one row (the 6x9 source has two-row accents).
* Only one app event queue per app thread. Helper threads that call `cz_ui_get_event` share
  the foreground queue.
* A detached app (did not quit within 3 s) keeps running and may still draw.
* Status bar polling uses `cz_battery_get`, `cz_wifi_status`, `cz_net_info`, `cz_bt_state` and
  `cz_player_status` once per second while the screen is on. Missing modules are weak
  references.
