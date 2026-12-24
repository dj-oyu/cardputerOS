//! A snapshot of inferred variable declarations. No SD access during layout.
use super::*;
use core::ffi::{c_char, c_void, CStr};
use core::ops::Range;

const KEY: &CStr = c"zcode.inlays";
extern "C" {
    fn cz_setting_get_int(key: *const c_char, default: i32) -> i32;
    fn cz_setting_set_int(key: *const c_char, value: i32) -> i32;
    fn cz_settings_save() -> i32;
    fn cz_czc_declarations(
        path: *const c_char,
        src: *const u8,
        len: usize,
        visit: unsafe extern "C" fn(*mut c_void, u32, u32, *const u8, usize),
        arg: *mut c_void,
    ) -> bool;
}

#[derive(Clone, Copy, PartialEq)]
pub(super) enum Mode {
    Off,
    Inline,
    Dotted,
    End,
}
pub(super) const OPTIONS: [(Mode, &str); 4] = [
    (Mode::Off, "Off"),
    (Mode::Inline, "Inline"),
    (Mode::Dotted, "Dotted + card"),
    (Mode::End, "Line end + card"),
];

pub(super) struct Hint {
    span: Range<usize>,
    ty: String,
}
struct Reader<'a> {
    rope: &'a Rope,
    src: &'a str,
    items: Vec<Hint>,
}

unsafe extern "C" fn collect(arg: *mut c_void, start: u32, len: u32, p: *const u8, n: usize) {
    let reader = &mut *arg.cast::<Reader>();
    let Some(span) = document::ts_range(reader.rope, [start, len]) else {
        return;
    };
    let before = reader.src[..span.start].trim_end();
    let after = reader.src[span.end..].trim_start();
    // CZC1 records definitions, not AST node kinds. Admit plain declarations
    // only, skipping typed bindings, parameters, destructuring and references.
    if !after.starts_with('=')
        || after.starts_with("=>")
        || !matches!(
            before.split_whitespace().next_back(),
            Some("const" | "let" | "var")
        )
    {
        return;
    }
    let Ok(ty) = core::str::from_utf8(core::slice::from_raw_parts(p, n)) else {
        return;
    };
    if ty.chars().any(char::is_control) || span.is_empty() {
        return;
    }
    reader.items.push(Hint {
        span,
        ty: String::from(ty),
    });
}

pub(super) fn read(rope: &Rope, src: &str, path: &CStr) -> Vec<Hint> {
    let mut reader = Reader {
        rope,
        src,
        items: Vec::new(),
    };
    if !unsafe {
        cz_czc_declarations(
            path.as_ptr(),
            src.as_ptr(),
            src.len(),
            collect,
            (&mut reader as *mut Reader).cast(),
        )
    } {
        return Vec::new();
    }
    reader.items.sort_unstable_by_key(|h| h.span.start);
    reader.items
}

pub(super) struct State {
    pub mode: Mode,
    version: Option<Rope>,
    path: String,
    items: Vec<Hint>,
    visible: Vec<(usize, Range<usize>)>,
}

impl Default for State {
    fn default() -> Self {
        let id = unsafe { cz_setting_get_int(KEY.as_ptr(), 0) };
        Self {
            mode: OPTIONS.get(id as usize).map_or(Mode::Off, |x| x.0),
            version: None,
            path: String::new(),
            items: Vec::new(),
            visible: Vec::new(),
        }
    }
}
impl State {
    pub fn apply(&mut self, mode: Mode) -> &'static str {
        self.mode = mode;
        self.clear();
        if unsafe { cz_setting_set_int(KEY.as_ptr(), mode as i32) != 0 || cz_settings_save() != 0 }
        {
            return "Hints changed (not saved)";
        }
        ""
    }
    pub fn clear(&mut self) {
        self.version = None;
        self.items = Vec::new();
        self.visible.clear();
    }
    pub fn sync(&mut self, e: &Editor, path: &str, check: &mut check::Checker) {
        if self.mode == Mode::Off {
            return;
        }
        if self.path != path
            || self
                .version
                .as_ref()
                .is_some_and(|v| !v.is_instance(&e.doc.text))
        {
            self.clear();
            self.path.clear();
            self.path.push_str(path);
        }
        if self.version.is_none()
            && is_ts(path)
            && path.starts_with("/sd/")
            && e.doc.text.len_bytes() <= 128 * 1024
            && e.doc.text.is_instance(&e.saved)
            && check.start(&e.doc, check::Action::Inlays).is_empty()
        {
            self.version = Some(e.doc.text.clone());
        }
    }
    pub fn accept(&mut self, items: Vec<Hint>) {
        if self.version.is_some() {
            self.items = items;
        }
    }
    pub fn begin(&mut self, rope: &Rope) {
        // A definition jump can replace the document while polling a report.
        if self.version.as_ref().is_some_and(|v| !v.is_instance(rope)) {
            self.clear();
        }
        self.visible.clear()
    }
    pub fn identifier(
        &mut self,
        start: usize,
        end: usize,
        last: usize,
        name: &str,
        focused: bool,
    ) -> Option<&str> {
        let i = self
            .items
            .binary_search_by_key(&start, |h| h.span.start)
            .ok()?;
        let hint = &self.items[i];
        if hint.span.end != end {
            return None;
        }
        if self.mode == Mode::Inline {
            return Some(if width(&hint.ty) > if focused { 460 } else { 168 } {
                "..."
            } else {
                &hint.ty
            });
        }
        self.visible.push((i, last - name.chars().count()..last));
        None
    }
    pub fn paint(&self, view: &layout::Layout, top: i32, bottom: i32, at: usize, cards: bool) {
        if self.visible.is_empty() {
            return;
        }
        let ui = widgets::Ui::screen();
        let mut card = None;
        let mut last_label = None;
        for (i, letters) in &self.visible {
            let hint = &self.items[*i];
            let focus = hint.span.contains(&at);
            let (x, ry, _, h, end, _) = view.glyph(letters.start);
            let y = ry - top + 13;
            if self.mode == Mode::Dotted {
                for j in letters.clone() {
                    let (gx, gy, w, gh, _, error) = view.glyph(j);
                    let gy = gy - top + 13;
                    if !error && gy >= 13 && gy + gh <= bottom {
                        for px in gx..gx + w {
                            if px % 3 != 0 {
                                ui.rect(px, gy + gh - 1, 1, 1, if focus { 0x7f3b } else { 0x55b6 });
                            }
                        }
                    }
                }
            }
            if y < 13 || y + h > bottom {
                continue;
            }
            if self.mode == Mode::End {
                let room = 316 - end - 5;
                let fits = tiny(&hint.ty) + 8 <= room;
                if last_label != Some(ry) {
                    let label = if fits { hint.ty.as_str() } else { "..." };
                    let w = tiny(label) + 8;
                    if w <= room {
                        ui.rounded(316 - w, y + 1, w, h - 2, 3, 0x21a7);
                        ui.label(320 - w, y + (h - 8) / 2, label, 0x86ba, 0x21a7);
                        last_label = Some(ry);
                    }
                    if fits {
                        continue;
                    }
                }
            }
            if focus && cards {
                card = Some((x, y, h, hint));
            }
        }
        if let Some((x, y, h, hint)) = card {
            let name = self.version.as_ref().unwrap().byte_slice(hint.span.clone());
            let name = String::from(name);
            floating(&ui, x, y, h, bottom, &name, &hint.ty);
        }
    }
}
fn tiny(s: &str) -> i32 {
    #[cfg(atlas)]
    {
        width(s)
    }
    #[cfg(not(atlas))]
    {
        s.chars().count() as i32 * 6
    }
}

fn floating(ui: &widgets::Ui, x: i32, y: i32, h: i32, bottom: i32, name: &str, ty: &str) {
    let msg = alloc::format!("{}: {}", name, ty);
    let mut line = msg.as_str();
    let clipped = width(line) > 288;
    if clipped {
        let mut used = width("...");
        for (i, c) in msg.char_indices() {
            used += width(c.encode_utf8(&mut [0; 4]));
            if used > 288 {
                line = &msg[..i];
                break;
            }
        }
    }
    let w = 20 + width(line) + if clipped { width("...") } else { 0 };
    let x = (x - 10).clamp(5, 315 - w);
    let y = if y + h + 31 <= bottom {
        y + h + 4
    } else {
        y - 28
    };
    const FACE: u16 = 0x29ea;
    ui.shadow(x, y, w);
    ui.rounded(x, y, w, 24, 6, 0x6473);
    ui.rounded(x + 1, y + 1, w - 2, 22, 5, FACE);
    let mut pen = x + 10;
    for (i, ch) in line.char_indices() {
        let ink = if i < name.len() {
            0xffff
        } else {
            match ch {
                '|' | '?' => 0xfdaa,
                ':' | '[' | ']' | '<' | '>' => 0xad7a,
                _ => 0x77b9,
            }
        };
        pen = text(pen, y + 4, ch.encode_utf8(&mut [0; 4]), ink, FACE, false);
    }
    if clipped {
        text(pen, y + 4, "...", DIM, FACE, false);
    }
}
