//! Foreground-only menu. The caller retains the live draft and handles HOME.
use super::*;

// Ctrl+L is -39 in the keyboard bridge. Build is a menu-only action.
#[cfg(node)]
pub(super) const BUILD_CZC: i32 = -41;

pub(super) enum Choice {
    Back(&'static str),
    Command(i32),
}

fn wait() -> i32 {
    let mut shift = 0;
    unsafe {
        cz_gfx_present();
        cz_zcode_wait(&mut shift)
    }
}

const ENTRIES: &[(&str, &str, i32)] = &[
    ("Open", "Ctrl+O", -25),
    ("New", "Ctrl+N", -24),
    ("Save", "Ctrl+S", -7),
    ("Save as", "Ctrl+Shift+S", -23),
    ("Find", "Ctrl+F", -26),
    #[cfg(node)]
    ("Run / Preview", "F5", -37),
    #[cfg(all(czc, node))]
    ("Build / CZC", "tsgo + esbuild", BUILD_CZC),
    #[cfg(czgitfs)]
    ("czgit", "Ctrl+K", -38),
    #[cfg(zclaw)]
    ("ZClaw", "Ctrl+L", -39),
    (
        "Settings",
        if cfg!(inlays) { "Font / Hints" } else { "Font" },
        0,
    ),
    ("Close editor", "", -8),
];

pub(super) fn menu(dirty: bool, #[cfg(inlays)] hints: &mut inlay::State) -> Choice {
    let ui = widgets::Ui::screen();
    let mut current: usize = 0;
    loop {
        ui.rect(0, 0, 320, 170, BG);
        ui.label(14, 8, "zcode  /  Menu", BLUE, BG);
        if ENTRIES.len() > 9 {
            ui.label(
                248,
                8,
                if current < 9 { "More v" } else { "More ^" },
                DIM,
                BG,
            );
        }
        let top = current.saturating_sub(8);
        for (i, (name, hint, _)) in ENTRIES.iter().enumerate().skip(top).take(9) {
            let y = 22 + (i - top) as i32 * 16;
            let bg = if current == i { BAR } else { BG };
            if current == i {
                ui.rounded(8, y, 304, 16, 4, bg);
            }
            text(16, y + 1, name, 0xffff, bg, false);
            ui.label(
                222,
                y + 5,
                hint,
                if current == i { 0xffff } else { DIM },
                bg,
            );
        }
        if ENTRIES.len() < 9 {
            ui.label(
                14,
                156,
                "Up/Down  Select     Enter  Open     Esc  Back",
                DIM,
                BG,
            );
        }
        match wait() {
            -1 => return Choice::Command(-1),
            -8 => return Choice::Back(""),
            -9 => current = (current + ENTRIES.len() - 1) % ENTRIES.len(),
            -10 => current = (current + 1) % ENTRIES.len(),
            10 => match ENTRIES[current].2 {
                0 => {
                    #[cfg(inlays)]
                    let page = preferences(&ui, hints);
                    #[cfg(not(inlays))]
                    let page = font_page(&ui);
                    if let Some(result) = page {
                        return result;
                    }
                }
                -8 if dirty => {
                    extern "C" {
                        fn cz_ui_confirm(
                            title: *const core::ffi::c_char,
                            msg: *const core::ffi::c_char,
                        ) -> bool;
                    }
                    if unsafe {
                        cz_ui_confirm(
                            c"Close editor".as_ptr(),
                            c"Discard unsaved changes?".as_ptr(),
                        )
                    } {
                        return Choice::Command(-8);
                    }
                    return Choice::Back("");
                }
                code => return Choice::Command(code),
            },
            _ => {}
        }
    }
}

#[cfg(atlas)]
fn font_page(ui: &widgets::Ui) -> Option<Choice> {
    let mut selected = atlas::smooth();
    loop {
        ui.rect(0, 0, 320, 170, BG);
        ui.label(12, 7, "zcode  /  Settings", BLUE, BG);
        ui.label(12, 23, "Editor font", 0xffff, BG);
        for (on, y, title) in [
            (true, 39, "Smooth  /  AA on"),
            (false, 95, "Bitmap  /  AA off  /  1:1"),
        ] {
            let active = selected == on;
            ui.rounded(9, y, 302, 51, 5, if active { BLUE } else { 0x3187 });
            ui.rounded(10, y + 1, 300, 49, 4, ACTIVE);
            ui.dot(20, y + 10, if active { BLUE } else { DIM });
            ui.label(29, y + 6, title, if active { 0xffff } else { DIM }, ACTIVE);
            if on == atlas::smooth() {
                ui.label(249, y + 6, "Current", GREEN, ACTIVE);
            }
            atlas::sample(
                19,
                y + 19,
                "const count: number = 42;   // 0O 1l iW _ |",
                0xffff,
                ACTIVE,
                on,
            );
            atlas::sample(
                19,
                y + 33,
                "<Text>日本語の表示  Hello!</Text>",
                GREEN,
                ACTIVE,
                on,
            );
        }
        ui.label(
            12,
            156,
            "Up/Down  Select    Enter  Apply    Esc  Cancel",
            DIM,
            BG,
        );
        match wait() {
            -1 => return Some(Choice::Command(-1)),
            -8 => return None,
            -9 | -11 => selected = true,
            -10 | -12 => selected = false,
            10 => return Some(Choice::Back(atlas::set(selected))),
            _ => {}
        }
    }
}

#[cfg(not(atlas))]
fn font_page(ui: &widgets::Ui) -> Option<Choice> {
    loop {
        ui.rect(0, 0, 320, 170, BG);
        ui.label(12, 7, "zcode  /  Settings", BLUE, BG);
        ui.label(12, 34, "Font: system bitmap", 0xffff, BG);
        ui.label(12, 52, "Smoothing requires a font atlas build.", DIM, BG);
        ui.label(12, 156, "Esc  Back", DIM, BG);
        match wait() {
            -1 => return Some(Choice::Command(-1)),
            -8 | 10 => return None,
            _ => {}
        }
    }
}

#[cfg(inlays)]
fn preferences(ui: &widgets::Ui, hints: &mut inlay::State) -> Option<Choice> {
    let mut picking = false;
    let mut current = 0;
    loop {
        let count = if picking { 4 } else { 2 };
        ui.rect(0, 0, 320, 170, BG);
        ui.label(
            12,
            8,
            if picking {
                "Settings  /  Inlay hints"
            } else {
                "zcode  /  Settings"
            },
            BLUE,
            BG,
        );
        for i in 0..count {
            let y = 25 + i as i32 * 24;
            let bg = if i == current { BAR } else { ACTIVE };
            ui.rounded(9, y, 302, 22, 4, bg);
            let label = if picking {
                inlay::OPTIONS[i].1
            } else {
                ["Editor font", "Inlay hints"][i]
            };
            text(19, y + 3, label, 0xffff, bg, false);
            if picking && hints.mode == inlay::OPTIONS[i].0 {
                ui.label(250, y + 7, "Current", GREEN, bg);
            } else if !picking && i == 1 {
                ui.label(
                    186,
                    y + 7,
                    inlay::OPTIONS[hints.mode as usize].1,
                    0xffff,
                    bg,
                );
            }
        }
        ui.label(12, 128, "Build / CZC provides inferred types.", DIM, BG);
        ui.label(
            12,
            151,
            "Up/Down  Select    Enter  OK    Esc  Back",
            DIM,
            BG,
        );
        match wait() {
            -1 => return Some(Choice::Command(-1)),
            -8 if picking => {
                picking = false;
                current = 1;
            }
            -8 => return None,
            -9 => current = (current + count - 1) % count,
            -10 => current = (current + 1) % count,
            10 if picking => return Some(Choice::Back(hints.apply(inlay::OPTIONS[current].0))),
            10 if current == 0 => {
                if let Some(choice) = font_page(ui) {
                    return Some(choice);
                }
            }
            10 => {
                picking = true;
                current = hints.mode as usize;
            }
            _ => {}
        }
    }
}
