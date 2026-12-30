# gui: graphics, fonts, UI framework

Owner: gui agent. Paths: `gui/gfx/**`, `gui/ui/**`, `include/cz/gfx.h`, `include/cz/ui.h`,
`tests/host/gui/**`. Scalable fonts are in [font.md](font.md), the HDMI driver in [hdmi.md](hdmi.md).

## What it is

| Part | Files | Summary |
|---|---|---|
| gfx | `gui/gfx/gfx.c` | Drawing contexts (below); the LCD's is a static 320x170 RGB565 frame buffer. Primitives clip to the clip rectangle and add their clipped bounding box to the dirty rectangle. `cz_gfx_present()` sends the union in **one** `cz_display_flush()`. Nothing is flushed while the display is off (the damage is kept). Overlays are composited into a second buffer at present time, so they never damage the app's pixels. Off-screen surfaces, save/restore, scroll, alpha. |
| text | `gui/gfx/text.c` | UTF-8 (uses libc `cz/utf8.h`), glyph lookup (dense range, sorted sparse table, fallback font chain), a box for missing glyphs, zero-width marks skipped, NFD composition (Latin accents, kana dakuten: macOS file names), ellipsis fitting, word wrap (spaces or CJK). |
| fonts | `gui/gfx/fonts/*.c` (generated) | `cz_font_5x7` (X11 5x7, PD), `cz_font_6x8` (X11 6x9 cropped, PD, plus generated box drawing, blocks, braille and DEC scan lines that tile), `cz_font_8x16` (the UI font: ProggyClean, MIT, 7 px advance in 16 rows despite the name; Latin-1, curly quotes, dashes, ellipsis, macron vowels), `cz_font_spleen16` (Spleen 8x16, BSD-2: everything else it has, Greek, Cyrillic, arrows, …), the fallback of 8x16, and `cz_font_ja12` (X11 12x13ja, PD: kana, CJK punctuation, fullwidth, 2965 JIS level-1 kanji), the fallback of Spleen; `cz_font_misaki8` (Misaki Gothic 8x8, free licence: 6694 glyphs, kana and JIS level-1 and -2 kanji), the fallback of `cz_font_6x8`, whose half-width katakana come from Misaki's 4x8 font. Regenerate with `python3 gui/gfx/tools/genfonts.py` (downloads and checks the SHA-256 of the sources). About 130 KB of rodata, 91 KB of it Japanese. |
| ui manager | `gui/ui/ui.c` | App registry (`.cz_app.*`). Started at `CZ_INIT_APP` if a display exists. Threads: `ui` (lifecycle, status, overlays), `uiinput` (global keys, routing), one `app:<id>` per app (64 KB stack). HOME (`CZ_KEY_HOME` = Fn+K, or Fn+Esc; apps with `CZ_APP_F_RAW_HOME` get Fn+K themselves; a USB keyboard's Home key, `src = CZ_KEY_SRC_EXT`, always goes to the app, and its Windows key pressed and released alone is HOME, decided after the power manager's hook so a tap that wakes the screen does only that) sends `QUIT`, waits up to 3 s (else warns and detaches the app), then starts `launcher`, or a built-in fallback menu ("Apps") if that app is missing or keeps ending by itself (three times in a row within a second of its start; closing the Home window on the desktop does not count). Hotkeys: brightness ±10 (min 10) and volume ±5 / mute show an OSD and save `display.brightness`, `audio.volume`, `audio.unmute_volume`. |
| status bar | `gui/ui/statusbar.c` | 12 px: title, keyboard layer tags (SHIFT/CAPS/SYM/FN), unread-notification dot, play/pause, BT, wired LAN icon (while the default route is a wired interface with link and address, `cz_net_info().wired`), WiFi bars (+ signal in dBm with `ui.status_rssi`), battery % + icon (charging bolt; + voltage with `ui.status_volts`, rounded to 10 mV), clock (`time.tz_min`, `time.24h`, `time.seconds`). The dBm and the voltage come from the same `cz_wifi_status` / `cz_battery_get` polls as the bars and the percentage (CYW43 refreshes its RSSI at most every 5 s), so they add no wakeups. Polled every 1 s but redrawn only when a value changed; while it shows seconds the manager re-arms the poll just after each wall-clock second (`ui_status_align_ms`, `cz_wallclock_us`). The poll stops while the display sleeps (PM listener). |
| overlays | `gui/ui/overlay.c` | Toast (bottom pill), OSD level bar, notification banner (top), and a notification list with an unread count. Toast and OSD also show above the task bar of the HDMI desktop. The SKK box (`cz_ime_overlay`, `cz_ime_cursor`) goes there through `wm_ime()`: at the caret, inside the client of the focused window. |
| window manager | `gui/ui/wm.c` | The HDMI desktop: windows, task bar, root menu, compositor, the desktop's mouse cursor (below). |
| wallpaper | `gui/ui/wallpaper.c` | The desktop's dithered wallpaper from the theme's accent (portable, host-tested; below). |
| scaler | `gui/ui/scaler.c` | Shrinks a fractional-scale desktop into the scan-out buffer: area average, dithered (portable, host-tested; below). |
| mouse | `gui/ui/pointer.c` | Pointing devices: cursor on the LCD or the desktop, clicks and wheel to the window manager and apps, `mouse` shell command (below). |
| widgets | `gui/ui/widgets.c` | Modal menu (popup list, scrollbar, type-ahead, optional values), line input (UTF-8, cursor, scrolling, password mask, Tab reveals), confirm, message, progress. They save the app area, dim it and restore it on close: **apps do not redraw after a dialog**. |
| shell | `gui/ui/ui_cmd.c` | `app [list]`, `app <id>`, `app home`, `app quit ID`, `app toast TEXT`, `app notify TITLE TEXT` (for tests/scripts); `screenshot [FILE]` writes the frame buffer as a 16-bit BMP (RGB565 bit fields, top-down; default `/sd/screenshot.bmp`), which `tools/czterm.py shot` fetches from the real device. |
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
| Dialogs | `cz_ui_menu(title, items, n, initial)` → index or -1; `cz_ui_menu_ex(…, values, …)`; `cz_ui_input(title, prompt, buf, len, password)` → length or -1; `cz_ui_input_kana(title, prompt, buf, len)` the same, starting in hiragana with `CZ_IME_SKK`; `cz_ui_confirm` → bool; `cz_ui_message`; `cz_ui_progress(title, msg, pct /* <0: busy */)` then `cz_ui_progress_done()` |
| Notices | `cz_ui_toast(msg, ms)`, `cz_ui_osd(label, pct, ms)`, `cz_ui_notify(title, msg)` (banner + list: `cz_ui_notifications()`, `_unread()`, `_clear()`). Callable from any thread (not from IRQs). |
| Apps | `cz_app_launch(id, arg)` (asynchronous: you then get QUIT), `cz_ui_home()`, `cz_app_count/get/find`, `cz_ui_foreground()`. `cz_app_quit(id)` asks a running app to quit (QUIT, as closing its window) and waits up to 3 s for its `main()` to return: 0, `-CZ_ENOENT` when it is not running, `-CZ_ETIMEDOUT`; `app quit ID` in the shell, and `elf run` uses it to replace a running ELF app |
| Apps added at run time | `cz_app_register(&app)` / `cz_app_unregister(&app)`: up to 32 apps besides the `CZ_APP` ones (the ELF apps, [elf.md](elf.md)); the `cz_app_t` stays the caller's and must live until it is unregistered. `-CZ_EEXIST` when the id is taken. Each change bumps `cz_app_generation()` and sends the launcher a REDRAW. Such an app may set `.run(self, arg)` instead of `.main(arg)`: the UI calls it on the app's thread with its own `cz_app_t` |
| Hardware apps | `.available = fn` in `CZ_APP(...)`: `bool fn(void)`. When it returns false, the launcher and the fallback menu leave the app out and `app list` marks it "(no hardware)". `app <id>` still starts it, so it should show a notice. `cz_app_listed(app)` combines this with `CZ_APP_F_HIDDEN`. Camera and Level use it for the Cardputer Zero Lite |
| App flags | `CZ_APP_F_HIDDEN` (not in launcher), `CZ_APP_F_FULLSCREEN` (no status bar), `CZ_APP_F_BACKGROUND_TICK` (ticks while the screen is off), `CZ_APP_F_RAW_HOME` (Fn+K = `CZ_KEY_HOME` with `CZ_MOD_FN` is delivered as a normal key; Fn+Esc and a HOME key without Fn still go home; set by terminal and ssh), `CZ_APP_F_TEXT_INPUT` (the app types text all the time: no arrows without Fn; set by terminal and python) |
| Arrows without Fn | While the foreground app takes no text, the UI turns F Z X C (no Shift/Ctrl/Alt/Sym/Fn) into Up Left Down Right, `ch` 0; Aa + key gives the letter. Decided at the press, repeats and release follow it. Not for keys of a USB keyboard (`src = CZ_KEY_SRC_EXT`): it has arrows, so its letters stay letters (also in the desktop's root menu). `cz_ui_set_text_input(true)` while an app reads text (returns the previous state; `cz_ui_input()` and the ssh session do it), `cz_ui_nav_keys_active()`. Setting `input.nav_keys` (default 1) |
| Misc | `cz_ui_set_title`, `cz_ui_set_fullscreen(bool)` (no status bar), `cz_ui_set_window_full(bool)` (the HDMI window over the whole monitor), `cz_ui_set_window_max(bool)` (maximised), `cz_ui_set_reflow(bool)`, `cz_ui_set_lcd_panel(bool)` with `cz_ui_lcd_begin()` / `cz_ui_lcd_end()` (a picture of its own on the LCD beside an HDMI window), `cz_ui_should_quit()` (poll it in long loops), `cz_ui_request_redraw()`, `cz_ui_request_tick()` (one `CZ_UI_EV_TICK` to the foreground app: something changed, draw the difference), `cz_ui_inject_key()` |
| Theme | `cz_theme()` → bg fg accent dim sel_bg sel_fg bar_bg bar_fg warn panel border ok; `cz_theme_select(CZ_THEME_DARK/CONTRAST)`, `cz_theme_set_accent(i)`, `cz_theme_accent(i)`, `cz_theme_accent_name(i)` |

Widget keys: Up/Down (wrap), PgUp/PgDn and Left/Right page, End, a letter jumps to the next
item starting with it, Enter/Space select, Esc/Backspace cancel. Input: Left/Right,
Up/Ctrl-A start, Down/End/Ctrl-E end, Backspace, Delete, Ctrl-U/K/W, Tab shows the password.

Rules: draw only from your app thread. Return from `main()` promptly on QUIT (3 s limit).
Ticks and flushes stop while the display is off (the tick timers themselves are stopped at
display sleep and restarted on wake, unless the app has `CZ_APP_F_BACKGROUND_TICK`). You get REDRAW on wake. Widgets ignore
RELEASE events and modifier keys.

An app does not have to be in the kernel: the same code can be an ELF app on the SD card, see
[elf.md](elf.md).

## Drawing contexts and HiDPI

All drawing goes through a **context** (`cz_gfx_ctx_t`): a surface (pixels, logical width and height,
`scale`, `stride`), clip, target, limit, dirty rectangle and a `present` hook. Each thread has one bound
(thread-local slot `CZ_TLS_GFX`, inherited by the threads it creates); `NULL` means the LCD's. Apps
still draw in **logical** 320x170 coordinates; with `scale` = k every primitive covers k x k physical
pixels and runs at physical resolution: anti-aliased shapes get smooth edges, `alpha_mask_scaled`
filters, text is rendered by FreeType at the physical size (font.md), so a window at scale 2 looks like a
640x340 app, not like a magnified one.

| Call | |
|---|---|
| `cz_gfx_ctx_init(&c, pixels, w, h, scale, present, arg)` | a context over a buffer of `w*scale x h*scale` RGB565 pixels (`c.screen.stride` for padded rows) |
| `cz_gfx_ctx_bind(thread, &c)` / `(thread, NULL)` | what a thread draws into; returns the previous one. `thread` NULL = the caller |
| `cz_gfx_ctx_current()`, `cz_gfx_ctx_default()`, `cz_gfx_scale()` | |
| `cz_gfx_ctx_rebind_all(from, to)` | every thread drawing into `from` (an app's helper threads too) now draws into `to`; used before a window's context is freed |
| `cz_gfx_copy(dst, src, rect)` | between contexts; the source scale may be a multiple of the destination's (box-filtered down) |
| `cz_gfx_ctx_set_shadow(&c, &shadow)` | every draw call aimed at `c`'s screen runs again on `shadow` (same logical size, its own scale), clipped like `c`; off-screen targets are not shadowed, `cz_gfx_copy` onto the screen is. The shadow keeps its own dirty rectangle, and `present` runs when either has damage. Used for the LCD mirror of a desktop window |
| `cz_gfx_pixels_save/restore/free` | save a rectangle at physical resolution (dialogs) |
| `cz_gfx_alpha_mask_scaled(x, y, w, h, a, aw, ah, fg)` | an 8-bit mask of any size into a logical rectangle (icons) |
| `cz_gfx_vtext(x, y, s, role, size, fg)`, `_width`, `_height`, `_fit` | proportional vector text (`CZ_VFONT_SANS` / `_SANS_BOLD`), `size` in logical px; bitmap fallback without FreeType |

The UI manager keeps per-app state in thread-local `CZ_TLS_UI`, so `cz_ui_*` calls of an app (and of
its helper threads) act on that app's window, not on "the foreground".

## HDMI desktop (window manager)

When a monitor is connected (`cz_hdmi_connected()`, setting `wm.enable`, default 1) the UI starts a
small stacking window manager in the spirit of JWM on the HDMI output, and every app runs in its own
window, all at the same time.

* **Desktop.** Logical size = mode / scale. The scale = `wm.scale` if set (an integer or a decimal:
  1.25, 1.5, ...), else `height / 480` (1080p: 2, 960x540 logical; 720p: 1), at most the largest scale
  that still fits a window and the task bar (1080p: 4, 720p: 3.25). A task bar (28 px) at the bottom: the
  Apps button, the pager (below), one button per window of the workspace shown (focused one
  highlighted), and the tray. The root menu (Apps button, Fn+Esc) lists the launcher apps with their
  icons, "Full screen" / "Leave full screen" (the focused window), "Show desktop" (minimises the workspace's windows) and "Turn screen off".
* **Tray** (`gui/ui/wm_tray.c`). What the LCD's status bar shows, in the same order and colours, from
  the same poll (`ui_status_get`, so it costs no extra polling): keyboard layer tags (SHIFT / CAPS, SYM,
  FN; locked ones in the accent), the unread-notification dot, play / pause, Bluetooth (accent with
  audio), wired LAN, the WiFi bars (the first one dim while connecting) with the signal in dBm
  (`ui.status_rssi`), the battery percentage and gauge (green while charging with a bolt, red at 15 %
  and below) with its voltage (`ui.status_volts`), and the clock (`time.seconds`, `time.24h`: AM / PM
  smaller at its right). Bars, boxes and the battery are rectangles; the bolt, the play mark and the
  Bluetooth rune are shapes rasterised once per desktop scale (4x4 samples a pixel), so the tray is
  sharp at every scale. A status change that keeps the tray's width (the seconds) redraws the tray
  only.
* **Workspaces** (`wm.workspaces`, 1 to 9, default 4; Settings > Display > *Workspaces*), as JWM's
  desktops. Every window is on one; the desktop shows one at a time, and the task bar lists only its
  windows.
  * **Pager.** One box per workspace after the Apps button (the work area's shape, 20 px tall): the
    windows as small boxes in stacking order (the focused one in the accent), the workspace shown lit,
    its number over them. A click shows that workspace; the wheel over the pager or over the bare
    desktop turns to the previous / next one; a title bar dragged onto a box sends its window there
    (it keeps the place it had before the drag).
  * **Keys.** Alt+1..9 shows workspace N, Alt+Shift+N sends the focused window to N (the workspace
    shown stays), Ctrl+Alt+Left / Right (Ctrl+Alt+Z / C) the previous / next one, around; with Shift
    the focused window comes along. A window being dragged when the workspace changes comes along too.
  * **Focus.** Showing a workspace focuses its top window. Focusing a window on another workspace (its
    app started again: `app ID`, the Apps menu) shows that workspace. A workspace without windows has
    no focus (`ui_wm_unfocus`): plain keys go to no app, the LCD shows "Workspace N of M" with the keys,
    and the status bar's title says "Workspace N". Closing its last window keeps a workspace shown,
    unless there is no window anywhere (then Home starts, as before). Unplugging the monitor on an
    empty workspace brings the focused window's app (or the top one) to the LCD.
  * New windows open on the workspace shown. With fewer workspaces (`wm restart`) the windows of the
    others go to the last one.
* **Scale in Settings.** Settings > Display > HDMI DESKTOP: *Desktop on HDMI* (`wm.enable`), *Scale
  (HiDPI)* (Auto, 1x, 1.25x, 1.5x, 1.75x, 2x, 2.5x, 3x, 4x, as far as they fit; the menu shows the
  desktop size of each), *Desktop size*, *Half resolution* (`wm.lowres`; only at 2x or 4x on the
  firmware planes, greyed otherwise), *Mirror window on LCD* (`wm.lcd`) and *Workspaces*
  (`wm.workspaces`, 1 (none) to 9). Each change is applied at
  once: `cz_ui_desktop_apply()` asks the UI manager for the same rebuild as `wm restart`, which keeps the
  windows and rescales them. `cz_ui_desktop_set_scale(pct)` saves `wm.scale` ("1.5" for 150) and
  applies it. `cz_ui_desktop_info()` (`include/cz/ui.h`) gives the mode, the scale now, the setting, the
  automatic and the largest scale, all in hundredths.
* **Fractional scales** (`gui/ui/scaler.c`). A scale f that is not an integer draws the whole desktop
  (windows, frames, task bar, wallpaper, cursor) at K = ceil(f) into a buffer of (mode / f) x K pixels
  (1.5x at 1080p: 1280x720 logical, drawn at 2x into 2560x1440) and shrinks what changed into the
  scan-out buffer at the end of each composition: every output pixel averages the K / f x K / f source
  pixels it covers (at most 3x3 taps, weights in 1/256 that sum to 256, computed once per desktop
  size), then is dithered to RGB565 (integer interleaved gradient noise), so gradients keep no bands
  and a flat colour stays exact. Text is drawn at K by FreeType, so it stays sharper than an enlarged
  1x picture, and windows keep the integer surface scale K. Only the damaged rectangle, widened by the
  taps' reach (`ui_scaler_span`), is shrunk; an idle desktop costs nothing. The scan-out stays the
  monitor's size, so the HDMI bandwidth is that of 1x or 2x. The cost is memory (the large buffer comes
  from the heap: 7 MiB at 1.5x, 10.1 MiB at 1.25x) and the shrink: on the device a focus change
  (about 150k window pixels) composes in 9.2 ms at 1.5x and 10.9 ms at 1.25x, against 1.2 ms at 2x.
  1.5x on a 1080p or 4K monitor is an exact 4:3 shrink (weights in quarters), which a NEON path does
  bit for bit like the generic loop (the host test compares them): 2.3 times faster on the device
  (1920x1080 in 68 ms instead of 154 ms at 1 GHz; `wm bench`), 5.5 times on the Mac.
  The shrink is shared with the worker cores (`shrink()` in `wm.c`, a scratch slot of the scaler per core) from 8192
  output pixels on: the whole screen in 18.9 ms instead of 68.9 ms on the device at 1 GHz.
  On battery, 1.5x idle draws the same as 2x (within 1 mA); a window moved twice a second costs about
  2 mA more than at 2x.
  Low-res mode does not apply. The mouse moves by monitor pixels at every scale (relative motion is
  converted with its remainder kept, so slow moves are not lost).
* **Wallpaper** (`gui/ui/wallpaper.c`, portable). A night-blue sky lit by the accent colour: a vertical
  gradient, a wide glow of the accent from the top right, a smaller one of a second hue (the accent's
  hue turned 50 degrees towards violet) at the bottom left, two silky strands of light across the upper
  half going from the second hue to the accent, a vignette. Painted in linear light (gamma 2); bright
  accents are toned down to the luminance of azure, so yellow or orange light the sky without turning
  it brown. RGB565 has 32/64 levels per channel, so every pixel is dithered (interleaved gradient noise)
  before it is cut to 5/6/5 bits: no bands. It is computed once per desktop size and theme into a buffer
  (4 MiB at 1080p) and composition copies rows from it. The picture is computed at half resolution and
  interpolated, with no divisions or square roots per sample (lookup tables), in bands of 16 rows with a
  yield between them: 214–319 ms at 1920x1024 on the device (662 ms per pixel without the tables at full
  resolution), 89 ms in low-res mode. A theme or accent change repaints it at once
  (`wm_theme_changed`). The high-contrast theme keeps a plain black background.
* **Windows.** Each app's window shows its app area, 320x158 logical pixels at the desktop scale (the
  title bar and the task bar do the status bar's job), or all 320x170 for `CZ_APP_F_FULLSCREEN` apps,
  under a 22 px title bar (app icon, title, minimise/maximise/close glyphs). New windows cascade.
* **Window sizes.** A window can have any size from 1x the app up to the work area. The app keeps its
  logical 320x170 screen (so nothing in an app changes, and the LCD mirror stays exact) unless it asks
  for more ("Larger screens" below); the largest
  view with its proportions is centred in the client area and bars fill the rest (theme background;
  black in full screen).
  * The surface is drawn at the next integer scale k (at most 12) and shrunk to the view by the
    area-averaging of `scaler.c` into a buffer of the window (`wm_win.view`). Only what the app
    changed is shrunk, once, when it is composed, so moving a window or the cursor stays a copy. A view
    exactly k times the app has no buffer and is copied from the surface; a view up to 4 % above an
    integer scale is snapped to it.
  * While an edge is dragged, the last surface is stretched (nearest) with no allocation; on release
    `layout()` makes the surface and the view for the new size, and the app gets REDRAW if k changed. A
    new surface starts with the old picture. Without memory the window stays stretched.
  * Maximise fills the work area without side borders (1080p: the app at exactly 6x). Full screen
    covers the monitor, without title and task bar (1080p: 6x with 66 px black bars above and below); the task bar
    comes back while the Apps menu is open or another window is in front. `x, y, cw, ch` keep the
    normal place and size meanwhile. Sizes follow a change of `wm.scale`; they are not saved when the
    window closes.
  * An app makes its own window full screen, and back, with `cz_ui_set_window_full(bool)` (ELF apps too), without the
    hint about the keys. The user's keys still work. The wish outlives unplugging: a new window starts with it.
* **Larger screens** (`cz_ui_set_reflow(true)`; the Terminal app, the SSH app during a session, and ELF apps that ask). The
  window's logical screen (`aw` x `ah`) then grows with the client instead of the scale: client / desktop
  scale, shown 1:1. A client too small for 320x158 at that scale gets that many logical pixels in the
  narrower direction, as many as fit in the other, and is shrunk as above.
  * The app reads `cz_gfx()->width/height` (status bar rows included) after the call and at every
    `CZ_UI_EV_REDRAW`; on the LCD, also after unplugging, they are 320x170. `layout()` makes a new surface and
    shadow; without memory the window keeps the ones it has and scales them. The flag survives plugging in
    and out; `wm` prints `app WxH` for such a window.
  * While an edge is dragged the old picture stays at the top left; the app gets its new size on release.
  * The LCD shows a 320x170 part of the shadow, chosen with `cz_ui_set_lcd_view(x, y)`. The terminal follows its
    cursor; an open dialog moves it to the middle of the window.
  * `cz_ui_set_window_max(true)` opens such a window maximised, also after plugging in again (the Web app).
* **A picture over a window** (`cz_ui_set_over()`, `cz_ui_over_frame()`; the Web app's WebGL). A small picture that changes often, and a cover above it, are planes 1 and 2 above the desktop's plane 0; the
  HVS enlarges the picture, so a frame costs a flush and one mailbox call. Plane 3 is then the mouse cursor. As planes are above all of the desktop, they are only used while nothing else is in front of the picture
  (menu, another window, a message) and `wm.scale` is a whole number; else, and in QEMU, `draw_over()` composes the same with the CPU (nearest pixels). `over_look()` decides before each frame. The `wm` command says
  which it is. `cz_ui_over_last()` lets it go together with the app's next present. Hidden with the output, a new size, the end of the window or of the desktop.
* **A panel on the LCD** (`cz_ui_set_lcd_panel(true)`; the Web app). The window then has no shadow, so nothing is drawn twice, and
  the LCD does not mirror it. Its 320x170 picture is what the app last drew between `cz_ui_lcd_begin()` and
  `cz_ui_lcd_end()`; the window manager shows it whenever the window has the focus. `begin` answers false on the LCD
  alone and with `wm.lcd=0`. Dialogs are on the monitor only. Kernel apps only.
* **ShapoGFX** (`cz/shapo.h`) draws at the window's own resolution and into the shadow, as `cz_gfx` does. `cz_shapo_raster()` gives its
  callback physical pixels, with `scale` of them for a logical one, and may call it twice.
  * `cz_ui_message` / `cz_ui_confirm` are centred in the larger screen and follow a resize while open. Menus,
    input boxes and hand-made layouts expect 320x170: turn it off for them.
  * `cz_gfx_save` keeps the screen's size, so clips that reached its edge follow a new size on `cz_gfx_restore`.
* **Multitasking.** Starting an app no longer stops the foreground one: it opens a new window (an app
  that is already running is focused instead). Keys go to the focused window's app. Closing a window
  (Alt+Q, or Esc in the app) ends that app only. Up to 8 windows.
* **Keys** (all with Alt, so apps keep every plain key): Alt+Tab / Alt+Shift+Tab cycle focus, Alt+Enter
  maximise/restore, Alt+Shift+Enter or Alt+F11 full screen, Alt+= / Alt+- 32 px wider / narrower (with the
  app's proportions), Alt+M minimise, Alt+Q or Alt+F4 close, Alt+arrows (or Alt+F/Z/X/C) move the window
  by 24 px (Shift: 4x). Fn+Esc (HOME) opens the root menu instead of going home; in the menu Up/Down
  (F/X), a letter jumps, Enter or Right starts, Esc or Left closes. Alt key releases are swallowed so an
  app never sees half a shortcut.
* **LCD.** The focused window is mirrored to the LCD, so the device still shows what you type into.
  Every window draws a second time into a 1x **shadow** context (`cz_gfx_ctx_set_shadow`, 320x170,
  54 KiB per window; larger with a larger screen), and the LCD copies the focused window's shadow: the LCD keeps the bitmap
  ProggyClean font and shows the very pixels the app draws without HDMI (not a scaled-down copy
  of the FreeType window). `wm.lcd=0`: no shadows; the LCD shows a static "Desktop on HDMI" card
  and is not redrawn (less SPI traffic).
* **Compositor.** Software and damage-driven. Windows draw into their own surfaces (`present` hook); a
  present, a cursor move or a window move only marks a rectangle as damaged (`compose()`: up to 8
  rectangles, overlapping or touching ones merge) and wakes the compositor thread "wmdraw". That
  thread draws a **frame**: every damaged rectangle, starting at the topmost window whose client
  covers it (nothing below is touched), rows copied with `memcpy`, then frames, the task bar, the
  menu and the cursor where they intersect; a fractional scale then shrinks it (above). Many changes
  between two frames cost one frame: a drag no longer redraws once per mouse report.
  * **Frames, not more than the monitor shows.** A frame starts at most once per refresh (16.7 ms at
    60 Hz), as soon as there is damage. Nothing runs while nothing changes: no timer, no vsync
    interrupt. The clock in the tray repaints once a minute through the status poll the UI already
    does.
  * **No tearing.** On the device there are three scan-out buffers (`wm.buffers`, 1 to 3; 12 MiB at
    1080p). A frame goes into one the monitor does not read: first the rectangles the last two
    frames changed are copied into it from the shown one, then the new damage is drawn, then the
    plane is pointed at it (SET_PLANE, about 30 us; the firmware takes it at the next vertical
    blank). A buffer is drawn into again only a refresh after it stopped being shown. With one
    buffer (QEMU's frame buffer, or `wm.buffers=1`) frames are drawn into the shown picture, and a
    moving window can tear: on the device a capture of a drag at 1.5x showed torn windows with one
    buffer and none with two or three.
  * **The mouse keeps moving.** The compositor runs at normal priority and yields after every band
    of about 48k pixels (at most 1.9 ms on the device), so the USB host's worker keeps polling the
    mouse while a large frame is drawn (the pointer thread, at high priority, only marks damage).
    wm_mx is held for the whole frame: whoever changes the desktop waits for it.
  * **CPU.** A frame that takes more than 3 ms asks the power manager for 300 ms at full clock
    (`cz_pm_request_boost`), so a drag runs at 1 GHz from its first frame instead of after the
    governor's next sample.
  * Measured on the device (1.5x on 1080p, the Home window dragged by `mouse move 700 350 150 10`):
    98 frames 17.3 ms apart (58 fps), 7.0 ms each: 4.4 ms shrink, 1.2 ms copying the last frames
    into the buffer, 1.1 ms drawing, 0.2 ms cache cleaning. Before, every report was composed at
    once, twice (the cursor, then the window: 6.9 ms each on average, 6.1 ms of it shrinking, at
    600 MHz), in the pointer thread, which runs above the USB host's worker: the mouse was polled
    less often while a window was dragged.
* **Low-res mode** (`wm.lowres=1`, hardware only, with an even scale): the desktop is rendered at half
  the mode (960x540 at 1080p, scale D/2) and the HVS scales it up: a quarter of the pixels to compose
  and scan out, slightly softer text. An odd scale ignores it (scale 3 would become 1x, twice as large).
* **Power.** The power manager's display sleep blanks HDMI too (`wm_power`), and the output is powered
  down (hdmi.md); "Turn screen off" in the menu does the same at once. Keys wake both. Measured on
  battery (power.md): the desktop at 1080p costs about 9–10 mA (40 mW) while idle at 2x or 1.5x, 6 mA
  at half resolution, nothing with the output off; moving a window twice a second adds 2 mA at 2x and
  4 mA at 1.5x.
* **Hot-plug.** Unplugging stops the desktop: the focused app moves back to the LCD (rebound, REDRAW),
  the others get QUIT. Plugging in starts it again and adopts the running app. A different mode on
  replug rebuilds the desktop (`wm restart`). While the display sleeps, unplugging takes effect at the wake (hdmi.md), and a
  monitor plugged in without a desktop running wakes the display. Test: `run_all.py -k desktop-sleep`.
* **Settings** `wm.enable` (1), `wm.scale` (0 = auto; 1 to 4, decimals allowed), `wm.lowres` (0),
  `wm.lcd` (1), `wm.buffers` (3; 1 or 2 to save memory), `wm.workspaces` (4; 1 to 9). Settings > Display
  or `wm restart` applies them without a reboot (through the UI manager: it also starts or stops the
  desktop as `wm.enable` says).
* **Shell** `wm` (desktop size, scale, output, LCD mode, for a fractional scale the drawing buffer and
  what it is shrunk to, the wallpaper's size and paint time,
  the number of buffers, frame statistics, the workspace shown, the window list with position, size,
  scale and workspace), `wm menu|next|max|full|min|close`, `wm move DX DY`, `wm size W H` (the
  client area, logical desktop pixels), `wm ws [N]` (show workspace N, or
  say which one is shown), `wm send N [follow]` (the focused window to workspace N), `wm on|off`,
  `wm restart`. `wm stats`: the frames since
  the last `wm stats`, where their time went (background, windows, bar and menu, cursor, shrink, cache
  cleaning, copying the last frames, flip), how far apart they came, how long they waited for the
  monitor and the longest stretch between two yields. `wm bench` (fractional scale): one whole-screen
  shrink by the fast path and by the generic loop.

Measured on the device (1920x1080, scale 2, three windows: Home, Settings, Music): 2.8–3.7 ms average
per composition, 76–89 ms for the first one (fonts loading). Idle with the desktop shown: 4.1 timer
wakeups/s (governor 1/s, status bar 1/s, Music's 1 s tick: the same sources as on the LCD). Display
asleep (HDMI off): 1.6 timer wakeups/s, the same as the build without HDMI with only the launcher.
Before tick timers were stopped in sleep and appkit pages stopped polling, the background windows
raised that to 2.85/s plus 12.9 I2C interrupts/s.

Limitations: a larger window enlarges the app and does not show more of it, except in Terminal and SSH; the drawing speed of a large Terminal has not been measured on the device; no window snapping; one
scan-out buffer in QEMU (frames can tear there), and the emulator GUI plugin (`emu/`) does not show
the HDMI output (czrun `hshot` does).

## Mouse

A USB mouse, trackball or tablet (`usbh_hid.c`, [usb-host.md](usb-host.md)) reports through
`cz_pointer_report()` (`include/cz/pointer.h`); `gui/ui/pointer.c` routes it. Without a device
nothing runs: its "uiptr" thread sleeps on a semaphore.

* **Motion.** Relative counts are summed until the thread takes them. Every button change is queued
  with the motion before it, so move-click-move keeps its order. Acceleration goes by speed, not by
  report: of the counts of a report that came dt after the one before (1 to 10 ms), those beyond
  1 count per ms count double. The same hand movement then moves the cursor as far whatever the
  mouse's report rate, and when the USB polls come late because the CPU is busy (before, "more than 4
  counts in one report" made the speed depend on the poll rate). At 250 reports/s that is the old
  rule. At `mouse.speed` 5 (1..10 scales everything) a count is one pixel of the monitor (a third of
  an LCD pixel), so a 1600 dpi mouse crosses a 1080p screen in about 2 cm. Tablets give absolute
  positions (0..32767 across the screen).
* **Resolution check.** `mouse` shows the last movement of a mouse: its reports, how far apart they
  came, the counts across and down and the most in one report. Move the mouse a known distance in a
  straight line (10 cm = 3.94 in): counts / inches = its dpi. `hid -v` shows where X and Y are in its
  report and how wide they are (a 16-bit field carries large moves in one report).
* **Display asleep.** The first event wakes the display (`cz_pm_activity`) and is swallowed: a click
  that wakes the screen presses nothing.
* **HDMI desktop.** A vector arrow, rasterised for the desktop scale (4x4 supersampled, black edge),
  drawn by the compositor over everything (moving it composes the old and new place only).
  * Edges and corners (from 5 logical px outside the frame to its border, 14 px along each side for a
    corner): the cursor becomes a double arrow, drag resizes; the opposite edge stays.
  * Title bar: drag moves the window, double click maximises / restores. The three marks
    minimise, maximise and close (on release over the same mark).
  * Task bar: a click on a task button focuses that window, or minimises it if it is already
    focused. The Apps button opens the root menu; a right click on the desktop or the bar does too.
  * Root menu: the row under the cursor is selected, a click starts it, a click outside closes it,
    the wheel moves the selection.
  * Windows: a click raises and focuses a window. In the client area the press, the motion while a
    button is held (the window keeps the pointer until the last button goes up) and the release go
    to the app, in its own logical 320x170 coordinates. The wheel goes to the window under the
    cursor.
* **LCD.** An 8x13 arrow in the overlay layer (no redraw of the app), hidden 4 s after the last
  movement and at the next key press. Motion is a third of the desktop speed (the screen is small).
  Events go to the foreground app.
* **Apps.** An app (or a widget, while it runs) that handles the mouse calls
  `cz_ui_set_pointer(true)` (it returns the previous state, so calls nest) and gets
  `CZ_UI_EV_POINTER` events: `ev.ptr` has x / y (logical, from the top of the screen, status bar
  included), `buttons` held, `pressed` / `released` (one button per event), `clicks` (2 for a double
  click: 400 ms, 6 px) and `wheel` / `pan` detents. Motion arrives only while a button is held or on
  the desktop's focused window, coalesced. `cz_ui_pointer_row(&ev.ptr, y0, row_h, n)` finds the row of a
  list. Apps that do not ask get the wheel as UP / DOWN keys (Shift+UP / DOWN, 3 lines, for text-input
  apps like the terminal) and pan as LEFT / RIGHT; a click only focuses their window.
* **Built in.**
  * appkit list pages (Settings, System, the USB app...): a click selects a row and acts as Enter
    (opens it, flips a toggle). On a slider or choice row, a click on the right end of the value
    steps it up, a click on the rest of the value steps it down. The wheel moves the selection, and
    the right (or "back") button goes back.
  * `cz_ui_menu`: the row under a click is selected and picked on release; a click outside
    cancels.
  * `cz_ui_message` / `cz_ui_confirm`: the buttons can be clicked.
  * Every modal: the right button cancels, the wheel is UP / DOWN.
  * Launcher: the wheel turns the carousel, a click on a side tile brings it to the middle, a click
    on the middle tile starts the app.
* **Shell** `mouse` (devices, reports, clicks, cursor, the last movement), and without a device:
  `mouse move DX DY [STEPS MS]` (counts, not accelerated; in STEPS reports MS ms apart, as a hand
  drags), `mouse at X Y` (screen logical pixels), `mouse to X Y` (0..32767),
  `mouse click|dclick [left|right|middle]`, `mouse down|up B`, `mouse wheel N`, `mouse pan N`.

## Tests

```sh
tests/host/gui/run.sh        # host: 115 checks (clipping, dirty/present merging, display-off,
                             # overlay compositing, shapes, blits, scroll, targets, text, wrap, blend); ASan+UBSan
tests/host/gui/emu_demo.sh   # builds -D CZ_SELFTEST_GUI into build/gui-demo, runs every widget in QEMU,
                             # screenshots to build/gui/demo/*.png, checks results, HOME during a dialog
```
Results: host 162/162 (with `test_scaled`: a 2x context, clipping, shapes, blits, save/restore,
scroll, bitmap and vector text, copy with down-scaling, contexts switched mid-save).
Host 174/174 with `test_shadow`: a 1x shadow of a 2x context gets the same pixels as drawing at 1x
directly (every primitive, alpha and text), follows the clip, reports its own damage to `present`,
is saved and restored with the screen, and is skipped for off-screen targets.
`run_all.py -k mouse`: `ui.mouse` (QEMU `--hdmi --mouse tablet`: the HID driver binds the tablet, a
title drag moves the window, a click on Settings > Sound opens the page in the window and a right click
goes back, double click maximises / restores, minimise mark + task button, the Apps menu's "Show
desktop", the close mark; `mouse-*.png`) and `ui.mouse-lcd` (`--mouse rel@1.2` behind a QEMU hub, no
HDMI: the LCD cursor, the wheel in Settings, a click opens a row, right click goes back;
`mouse-lcd-*.png`). `run_all.py -k ui.keyboard`: a USB keyboard (QEMU usb-kbd, [input.md](input.md)
"External keyboards"): `f` + Enter in the launcher opens Files (no arrow), the Windows key goes
HOME, Home edits the Terminal's line; `keyboard-launcher-f.png`, `keyboard-terminal.png`,
`keyboard-settings.png` (Settings > Keyboard > USB keyboard layout).
`run_all.py -k desktop` (`ui.desktop`): QEMU `--hdmi 1920x1080`, three windows, the root menu (a letter
jump + Enter starts Terminal), Alt+Tab, Alt+Enter, Alt+Q, the LCD mirror, unplug (focused app back on the
LCD) and replug; screenshots `desktop-home`, `-windows`, `-menu`, `-max`, `-lcd-mirror`,
`-unplugged-lcd`, `-replugged`.
`run_all.py -k desktop-resize` (`ui.desktop-resize`): `--hdmi --mouse tablet`, drags of a corner and the
left edge, the smallest size, a click on a row of a shrunk app, Alt+= / Alt+-, `wm size`, maximise,
full screen by the keys and the Apps menu and back, a change of scale; `desktop-resize-*.png`.
`run_all.py -k desktop-reflow`: `ui.desktop-reflow` (columns and rows after a drag, maximised, full screen, small,
unplugged and plugged in again, `term.reflow=0`; the LCD's part), `ui.desktop-reflow-ssh` (the host's view of the
size) and `ui.desktop-reflow-dialog` (a dialog resized while open, the line editor and `edit`);
`desktop-reflow-*.png`.
`run_all.py -k desktop-workspaces` (`ui.desktop-workspaces`): `--hdmi`, Alt+2 shows an empty workspace
(no window has the focus, no app is in the foreground, the LCD shows its card), an app started there
opens there, Alt+Shift+3 sends it away, Ctrl+Alt+Right follows it with the focus, `app settings` goes back
to workspace 1, a click on the pager's fourth box shows workspace 4, the Settings title bar dragged onto
box 2 sends the window there, and Alt+Q on the only window of workspace 3 stays on workspace 3;
`desktop-ws-1`, `-2-empty`, `-2-lcd`, `-pager`.
Host 272/272 with `test_scaler`: the 4 -> 3 taps are 192/64, 128/128, 64/192; growing or halving is
refused; at 1.25x, 1.5x, 1.75x, 2.5x and 3.5x for 1920 and 1080 every output pixel's weights sum to 256
inside the source; a flat colour comes out exact; a ramp keeps rising; redoing only the span of a
changed rectangle gives the same pixels as shrinking everything. `test_wallpaper`: every accent (and white, black) gives a dark picture that darkens
downwards, the same pixels whether painted whole or in bands of 16 rows, no bands down a column (the
mean run of equal pixels stays under 4; without the dithering all ten accents fail), sizes 0 refused,
1x1 painted.
`run_all.py -k desktop-scale` (`ui.desktop-scale`): `--hdmi`, the wallpaper has no bands down a column
(mean run 1.2 pixels in the half-size shot) and darkens downwards; Settings > Display > Scale (HiDPI):
the menu picks 3x (640x360, the windows at k=3, the other window kept), Left steps 2.5x, 2x, 1.75x, 1.5x,
1.25x, 1x, Auto, and `wm.scale` is saved; the menu then picks 1.5x (1280x720 drawn at 2x into 2560x1440,
`wm.scale` = 1.5), the shrunk wallpaper still has no bands (1.4 pixels), and a tablet drag of (150, 90)
monitor pixels moves the window by (200, 120) in the 2x buffer; `desktop-wallpaper.png`,
`desktop-scale-menu.png`, `desktop-scale3.png`, `desktop-scale150.png`, `desktop-scale150-dragged.png`.
Earlier results: host 115/115. Emulator demo PASS, `idle 5 s: 0 flushes, CPU idle 99%`.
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
* Japanese in the UI font (`cz_font_8x16` → `cz_font_ja12`) has JIS level-1 kanji only; level-2 kanji
  exist in the terminal font (`cz_font_misaki8`). Hangul and emoji show as boxes.
* 6x8 accented capitals merge the accent into one row (the 6x9 source has two-row accents).
* Only one app event queue per app thread. Helper threads that call `cz_ui_get_event` share
  the foreground queue.
* A detached app (did not quit within 3 s) keeps running and may still draw.
* Status bar polling uses `cz_battery_get`, `cz_wifi_status`, `cz_net_info`, `cz_bt_state` and
  `cz_player_status` once per second while the screen is on. Missing modules are weak
  references.

### RGB565 color-key blits

At scale one, clipped rows use NEON selection in 32-pixel groups and a
scalar remainder. Overlap with the destination starting inside the input
row uses forward scalar traversal. Scaled targets keep the existing pixel
expansion. For a kernel DMA-pool source and a cached framebuffer, clipped
widths from 64 through one LCD row use a 64-byte-aligned 640-byte stack
row. This lets memcpy issue consecutive reads before the blend without a
frame-sized intermediate or persistent allocation. Shadow and dirty-region
handling are unchanged. The GUI host suite checks clipped rows and tails.
The Maps hardware benchmark exercises the DMA path.

### Colour-key composition

For non-overlapping RGB565 rows the AArch64 NEON path tests groups of
32 pixels. A transparent group leaves the destination untouched. An
opaque group only writes it. Mixed groups select pixels against the
previous background. Clipping preserves the original source pitch.
Forward overlap that requires sequential writes uses the scalar loop.
