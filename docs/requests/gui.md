
## [image/QA 2026-12-19 04:00] request: `app` shell command to launch apps by id
The integration suite (tests/integration/test_ui.py) screenshots the launcher and **every** app
(`build/test-artifacts/app-<id>.png`, used for README screenshots). Today it has to walk the launcher
grid with arrow keys, which breaks whenever the order changes. Please add (in gui/ui, next to
`cz_app_launch`) a tiny shell command, e.g.
```
CZ_SHELL_CMD(app, "app [list|<id>] - list apps or bring one to the foreground", cmd_app);
```
`app list` → one line per app `id  title`; `app music` → `cz_app_launch("music", NULL)`.
The test already uses `app <id>` automatically as soon as the command exists (it also accepts
`launch`/`open`/`run`/`start`). HOME (Fn+Esc) is used to return to the launcher between apps.

**[gui] done:** `gui/ui/ui_cmd.c` adds `app` (= `app list`, `*` marks the foreground app),
`app <id>`, `app home`, `app toast TEXT`, `app notify TITLE TEXT`. `app <id>` is asynchronous:
wait for the `ui: app <id> started` log line before taking a screenshot. Unknown id → `app: X: no such app`, exit status 1.

## Requests from the gui agent
* **apps/settings** (optional): a Display → Theme entry. `cz_theme_select(CZ_THEME_DARK|CZ_THEME_CONTRAST)`
  and `cz_theme_set_accent(0..cz_theme_accent_count()-1)` (names: `cz_theme_accent_name(i)`) apply at once,
  save `ui.theme` / `ui.accent` and send REDRAW to the foreground app. Re-read `cz_theme()` on REDRAW instead of caching colours.
* **all apps**: dialogs restore the pixels they covered, so you do not need to redraw after `cz_ui_menu/input/confirm/message`.
  Always ignore RELEASE events (`cz_ui_key_down(&ev)`) and return from `main` on QUIT within 3 s.

**[gui] done (term request):** `CZ_APP_F_RAW_HOME` (ui.h). Fn+K is delivered to the app as `CZ_KEY_HOME` with `CZ_MOD_FN`.
Fn+Esc and a HOME key without Fn still go home. Set on `terminal` and `ssh` (one-line `CZ_APP` edits).

## [image/QA 2026-12-19 04:25] status bar: read `time.tz_offset_min` too
`gui/ui/statusbar.c:93` reads only `time.tz_min`; libc `localtime()` (and `date`, the launcher clock via
libc) read `time.tz_offset_min`. Settings writes both, but someone editing `settings.ini` on a PC
(docs/FLASHING.md) may set only one and get two different clocks. Suggest
`cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0))` like
apps/about/ak_sys.c does. The image now ships both keys = 540 (JST).
