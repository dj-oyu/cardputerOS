#[cfg(atlas)]
#[path = "atlas.rs"]
mod atlas;
#[cfg(typescript)]
#[path = "check.rs"]
mod check;
#[cfg(heap_profile)]
#[path = "heap_profile.rs"]
mod heap_profile;
#[cfg(inlays)]
#[path = "inlay.rs"]
mod inlay;
#[path = "layout.rs"]
mod layout;
#[path = "settings.rs"]
mod settings;
#[path = "sketch.rs"]
mod sketch;
#[path = "storage.rs"]
mod storage;
#[path = "widgets.rs"]
mod widgets;
use super::*;
use alloc::{boxed::Box, vec};
use core::alloc::{GlobalAlloc, Layout};
use core::fmt::Write;
use core::sync::atomic::{AtomicPtr, Ordering};

// A HOME switch terminates the app thread. Move the draft out of that
// thread until the next launch. No filesystem operations on the quit path.
struct Draft {
    editor: Editor,
    file: storage::File,
}
static DRAFT: AtomicPtr<Draft> = AtomicPtr::new(core::ptr::null_mut());

extern "C" {
    fn cz_memalign(align: usize, size: usize) -> *mut u8;
    fn cz_free(p: *mut u8);
    fn cz_zcode_panic() -> !;
    fn cz_zcode_wait(shift: *mut u8) -> i32;
    fn cz_zcode_back(from_zclaw: bool);
    #[cfg(not(atlas))]
    fn cz_zcode_text(x: i32, y: i32, p: *const u8, n: usize, fg: u16, bg: u16, tiny: i32) -> i32;
    fn cz_gfx_fill_rect(x: i32, y: i32, w: i32, h: i32, c: u16);
    fn cz_gfx_present();
    fn cz_time_us() -> u64;
    pub(super) fn cz_yield();
    #[cfg(atlas)]
    fn cz_gfx_pixel(x: i32, y: i32, c: u16);
    #[cfg(not(atlas))]
    fn cz_gfx_text_width_n(p: *const u8, n: usize, font: *const u8) -> i32;
    #[cfg(not(atlas))]
    static cz_font_8x16: u8;
}
struct Heap;
unsafe impl GlobalAlloc for Heap {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = cz_memalign(l.align().max(32), l.size());
        #[cfg(heap_profile)]
        if !p.is_null() {
            heap_profile::allocated(l.size());
        }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, _l: Layout) {
        #[cfg(heap_profile)]
        heap_profile::freed(_l.size());
        cz_free(p)
    }
}
#[global_allocator]
static HEAP: Heap = Heap;
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { cz_zcode_panic() }
}

const BG: u16 = 0x18e3;
const FG: u16 = 0xdebb;
const BLUE: u16 = 0x4d9f;
const DIM: u16 = 0x94b2;
const CODE: u16 = 0xfd93;
const BAR: u16 = 0x0376;
const ACTIVE: u16 = 0x29a7;
const ERROR: u16 = 0xfacb;
const GREEN: u16 = 0x670f;

fn fill(x: i32, y: i32, w: i32, h: i32, c: u16) {
    unsafe { cz_gfx_fill_rect(x, y, w, h, c) }
}
fn text(x: i32, y: i32, s: &str, fg: u16, bg: u16, tiny: bool) -> i32 {
    #[cfg(atlas)]
    {
        // Center the same 12px code face in 8px labels and 16px rows.
        let y = y + if tiny { -2 } else { 2 };
        let mut pen = x;
        for ch in s.chars() {
            if pen >= 320 {
                break;
            }
            atlas::label(ch, pen, y, fg, bg);
            pen += atlas::advance(ch, 1);
        }
        pen
    }
    #[cfg(not(atlas))]
    unsafe {
        cz_zcode_text(x, y, s.as_ptr(), s.len(), fg, bg, tiny as i32)
    }
}
fn width(s: &str) -> i32 {
    #[cfg(atlas)]
    {
        s.chars().map(|ch| atlas::advance(ch, 1)).sum()
    }
    #[cfg(not(atlas))]
    unsafe {
        cz_gfx_text_width_n(s.as_ptr(), s.len(), &cz_font_8x16)
    }
}

fn is_ts(path: &str) -> bool {
    path.rsplit_once('.').is_some_and(|(_, ext)| {
        ["ts", "tsx", "jsx"]
            .iter()
            .any(|s| ext.eq_ignore_ascii_case(s))
    })
}

fn is_js(path: &str) -> bool {
    path.rsplit_once('.').is_some_and(|(_, ext)| {
        ext.eq_ignore_ascii_case("js") || ext.eq_ignore_ascii_case("mjs")
    })
}

/// The text, NUL-terminated.
fn source(e: &Editor) -> Result<String, &'static str> {
    let snapshot = e.doc.text.clone();
    let mut src = String::new();
    src.try_reserve_exact(snapshot.len_bytes()+1).map_err(|_| "Not enough memory")?;
    for (i, chunk) in snapshot.chunks().enumerate() {
        src.push_str(chunk);
        if i % 32 == 31 { unsafe { cz_yield() } }
    }
    src.push('\0');
    Ok(src)
}

#[cfg(node)]
fn preview(e: &Editor, path: &str, build: bool) -> Result<bool, &'static str> {
    use alloc::ffi::CString;
    extern "C" {
        fn cz_node_preview(path: *const core::ffi::c_char, src: *const u8, len: usize, compile: i32) -> i32;
    }
    let compile = is_ts(path);
    if build && !(path.starts_with("/sd/")
        && matches!(path.rsplit_once('.'), Some((_, "ts" | "tsx" | "jsx")))) {
        return Err("Build requires SD TS, TSX or JSX");
    }
    if !compile && !is_js(path) {
        return Err("Open a C, JS, TS, JSX or TSX file");
    }
    let name = CString::new(path).map_err(|_| "Invalid path")?;
    let src = source(e)?;
    // Start or refresh the idle owner from the editor. A thread created
    // inside the preview process would keep that process alive on Esc.
    #[cfg(typescript)]
    if compile && !(cfg!(esbuild) && path.starts_with("/sd/"))
        && unsafe { check::cz_zcode_check_async(core::ptr::null_mut()) } != 0 {
        return Err("Compiler busy");
    }
    // Modal lifetime. The native side joins the process before either borrow ends.
    let mode = if build { 2 } else { compile as i32 };
    Ok(unsafe { cz_node_preview(name.as_ptr(), src.as_ptr(), src.len()-1, mode) } < 0)
}

fn draw(e: &mut Editor, path: &str, msg: &str, frame: &mut layout::Frame, from_zclaw: bool) {
    let d = &e.doc;
    let row = d.text.byte_to_line(d.at);
    let col = d.text.byte_to_char(d.at) - d.text.line_to_char(row);

    fill(0, 0, 320, 170, BG);
    let ui = widgets::Ui::screen();
    ui.rect(0, 0, 320, 13, ACTIVE);
    let title = if path.is_empty() {
        "Untitled"
    } else {
        path.strip_prefix("/sd/").unwrap_or(path)
    };
    let tab = if title.is_ascii() {
        (title.len() as i32 * 6 + 22).clamp(78, 206)
    } else {
        206
    };
    ui.rounded(0, 0, tab, 16, 3, BG);
    ui.rect(2, 0, tab - 4, 1, BLUE);
    if title.is_ascii() {
        let offset = title.len().saturating_sub(30);
        ui.label(6, 3, &title[offset..], FG, BG);
    } else {
        let mut x = 4;
        for c in title.chars() {
            if x > 180 {
                break;
            }
            x = text(x, -1, c.encode_utf8(&mut [0; 4]), FG, BG, false);
        }
    }
    if !d.text.is_instance(&e.saved) {
        ui.dot(tab - 10, 6, CODE)
    }
    ui.label(
        244,
        3,
        if is_ts(path) {
            match path.rsplit('.').next() {
                Some(s) if s.eq_ignore_ascii_case("tsx") => "TSX",
                Some(s) if s.eq_ignore_ascii_case("jsx") => "JSX",
                _ => "TYPESCRIPT",
            }
        } else if is_js(path) {
            "JAVASCRIPT"
        } else if sketch::is_c(path) {
            "TINYGL C"
        } else if e.source {
            "SOURCE"
        } else {
            "PREVIEW"
        },
        BLUE,
        ACTIVE,
    );
    ui.label(212, 3, e.ime.label(), GREEN, ACTIVE);
    let c = sketch::is_c(path);
    let help = c && msg.starts_with("? ");
    let diagnostic = (is_ts(path) && msg.starts_with("TS") || c && msg.starts_with("GL ") || help)
        && !e.ime.pending();
    layout::document(e, row, frame, is_ts(path) || is_js(path) || c, c, diagnostic);
    if e.ime.pending() {
        fill(0, 141, 320, 16, ACTIVE);
        fill(0, 141, 2, 16, BLUE);
        let display = e.ime.display();
        let mut tail = display.as_str();
        while width(tail) > 310 {
            tail = &tail[tail.chars().next().unwrap().len_utf8()..];
        }
        text(5, 141, tail, 0xffff, ACTIVE, false);
    }
    ui.rect(0, 157, 320, 13, BAR);
    frame.label.clear();
    let _ = if row >= 9999 || col >= 9999 {
        write!(frame.label, "{}:{}", row + 1, col + 1)
    } else {
        write!(frame.label, "Ln {}  Col {}", row + 1, col + 1)
    };
    if diagnostic {
        const PANEL: u16 = 0x2905;
        ui.rect(0, 133, 320, 37, PANEL);
        ui.rect(0, 133, 3, 37, if help { BLUE } else { ERROR });
        let mut parts = msg.splitn(3, ' ');
        let code = parts.next().unwrap_or("");
        let location = parts.next().unwrap_or("");
        let message = if help { &msg[2..] } else { parts.next().unwrap_or("") };
        let (line, col) = location.split_once(':').unwrap_or(("?", "?"));
        frame.label.clear();
        let _ = if help {
            write!(frame.label, "TinyGL")
        } else if col == "1" && c {
            write!(frame.label, "{}   Ln {}", code, line)
        } else {
            write!(frame.label, "{}   Ln {}  Col {}", code, line, col)
        };
        ui.label(8, 136, &frame.label, if help { BLUE } else { ERROR }, PANEL);
        if frame.error.is_some() {
            ui.label(242, 136, "^E Jump", 0xffff, PANEL);
        }
        let end = message.floor_char_boundary(50);
        let split = if end < message.len() {
            message[..end].rfind(' ').unwrap_or(end)
        } else {
            end
        };
        text(8, 147, &message[..split], 0xffff, PANEL, true);
        let rest = message[split..].trim_start();
        if rest.len() > 50 {
            text(
                8,
                158,
                &rest[..rest.floor_char_boundary(47)],
                0xffff,
                PANEL,
                true,
            );
            text(290, 158, "...", 0xffff, PANEL, true);
        } else {
            text(8, 158, rest, 0xffff, PANEL, true);
        }
        unsafe { cz_gfx_present() }
        return;
    }
    ui.label(5, 160, &frame.label, 0xffff, BAR);
    ui.label(
        111,
        160,
        if !msg.is_empty() {
            msg
        } else if e.ime.pending() {
            "Space Convert  Enter OK  Esc"
        } else if !e.ime.label().is_empty() {
            "Shift Read  q Kana  l ASCII"
        } else if from_zclaw && c {
            "Esc ZClaw   F5 Run   ^S Save"
        } else if from_zclaw {
            "Esc ZClaw   ^M Menu   ^S Save"
        } else if c {
            "F5 Run ^Enter Check ^Space List"
        } else {
            "Esc Home    ^M Menu   ^S Save"
        },
        0xffff,
        BAR,
    );
    #[cfg(typescript)]
    frame.popup.draw(&ui, frame.caret, &mut frame.label);
    unsafe { cz_gfx_present() }
}

#[cfg(rope_bench)]
fn benchmark() {
    extern "C" {
        fn cz_zcode_heap() -> usize;
        fn cz_log(level: i32, tag: *const core::ffi::c_char, format: *const core::ffi::c_char, ...);
    }
    let mut editor = Editor::new(&"abcd123\n".repeat(LIMIT / 8 - 8), false);
    let base = unsafe { cz_zcode_heap() };
    let start = unsafe { cz_time_us() };
    for _ in 0..32 {
        assert!(editor.replace(0, 0, "x", 1));
    }
    let elapsed = unsafe { cz_time_us() } - start;
    let used = unsafe { cz_zcode_heap() } as i64 - base as i64;
    let start = unsafe { cz_time_us() };
    for _ in 0..32 {
        editor.history(false);
    }
    let undo = unsafe { cz_time_us() } - start;
    assert!(editor.doc.text.is_instance(&editor.saved));
    unsafe {
        cz_log(
            2,
            c"zcode".as_ptr(),
            c"rope: 32 inserts %u us, heap delta %d B, 32 undo %u us".as_ptr(),
            elapsed as u32,
            used as i32,
            undo as u32,
        );
    }
}

fn blank() -> Draft {
    Draft {
        editor: Editor::new("", false),
        file: storage::File::default(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn cz_zcode_run(path: *const core::ffi::c_char, from_zclaw: bool) {
    let requested = if path.is_null() {
        None
    } else {
        unsafe { core::ffi::CStr::from_ptr(path) }.to_str().ok().map(alloc::string::String::from)
    };
    #[cfg(atlas)]
    atlas::load_setting();
    #[cfg(heap_profile)]
    heap_profile::redraws();
    #[cfg(rope_bench)]
    benchmark();
    let ptr = DRAFT.swap(core::ptr::null_mut(), Ordering::AcqRel);
    if !ptr.is_null() {
        // swap takes exclusive ownership of the Box left by edit().
        let draft = unsafe { Box::from_raw(ptr) };
        edit(*draft, "Restored draft   Ctrl+S Save", from_zclaw);
        return;
    }
    match storage::open(requested.as_deref().unwrap_or("/sd/zcode.md"), requested.is_none()) {
        Ok(draft) => edit(draft, "", from_zclaw),
        Err(reason) => {
            let mut msg = reason;
            loop {
                fill(0, 0, 320, 170, BG);
                text(8, 54, "Cannot open document", CODE, BG, false);
                text(8, 78, msg, FG, BG, true);
                text(
                    8,
                    103,
                    "Ctrl+O Open   Ctrl+N New   Esc Back",
                    BLUE,
                    BG,
                    true,
                );
                unsafe { cz_gfx_present() }
                match unsafe { cz_zcode_wait(&mut 0) } {
                    -1 => return,
                    -8 => return unsafe { cz_zcode_back(from_zclaw) },
                    -24 => return edit(blank(), "", from_zclaw),
                    -25 => match storage::pick(false) {
                        Ok(Some(draft)) => return edit(draft, "", from_zclaw),
                        Err(e) => msg = e,
                        _ => {}
                    },
                    _ => {}
                }
            }
        }
    }
}

fn edit(draft: Draft, mut msg: &'static str, from_zclaw: bool) {
    let Draft {
        editor: mut e,
        mut file,
    } = draft;
    let mut frame = layout::Frame::default();
    let mut query = String::new();
    let mut shift = 0u8;
    let mut report = sketch::Report::default();
    #[cfg(typescript)]
    let mut check = check::Checker::default();
    loop {
        if let Some(result) = file.finish(&mut e) {
            msg = result;
        }
        if msg.is_empty() && file.busy() {
            msg = "Saving...";
        }
        #[cfg(typescript)]
        check.sync(&file.path);
        frame.error = None;
        #[cfg(inlays)]
        frame.hints.sync(&e, &file.path, &mut check);
        #[cfg(not(typescript))]
        let status = msg;
        #[cfg(typescript)]
        let status = if msg.is_empty() && is_ts(&file.path) && !e.ime.pending() {
            check.poll(&mut e, &mut file, &mut frame);
            if frame.popup.open() {
                frame.popup.hint()
            } else {
                check.status(&mut frame.error)
            }
        } else {
            msg
        };
        let status = match report.show(&e.doc) {
            Some((text, span)) if msg.is_empty() && sketch::is_c(&file.path) => {
                frame.error = span;
                text
            }
            _ => status,
        };
        draw(&mut e, &file.path, status, &mut frame, from_zclaw);
        let key = unsafe { cz_zcode_wait(&mut shift) };
        // Redraw wakes a blocked editor. A modal prompt or HOME can consume
        // that event too, so also collect before rendering and on resume.
        msg = file.finish(&mut e).unwrap_or("");
        if key == -2 {
            continue;
        }
        report.key();
        #[cfg(typescript)]
        let completing = frame.popup.completing();
        #[cfg(typescript)]
        {
            check.key();
            if let Some(hint) = frame.popup.key(key, &mut e, &mut file) {
                msg = hint;
                continue;
            }
        }
        if key < 0 && !matches!(key, -15 | -16 | -2) {
            e.group = Kind::Other;
        }
        match e.ime.feed(key, ime::lookup) {
            ime::Action::Update => continue,
            ime::Action::Notice(s) => {
                msg = s;
                continue;
            }
            ime::Action::Insert(s) => {
                if !e.put(&s) {
                    msg = "1 MiB limit"
                }
                continue;
            }
            ime::Action::Pass => {}
        }
        // Only an unconsumed Esc navigates. The menu's Close command
        // still has its own discard confirmation and save guard below.
        let key = if key == -8 {
            unsafe { cz_zcode_back(from_zclaw) };
            -1
        } else if key == -40 {
            match settings::menu(!e.doc.text.is_instance(&e.saved), #[cfg(inlays)] &mut frame.hints) {
                settings::Choice::Back(note) => {
                    msg = note;
                    continue;
                }
                settings::Choice::Command(code) => code,
            }
        } else {
            key
        };
        let key = if key == -37 && sketch::is_c(&file.path) {
            match report.start(&mut e, &file.path, true) {
                Ok(true) => -1,
                Ok(false) => continue,
                Err(note) => { msg = note; continue; }
            }
        } else { key };
        #[cfg(node)]
        let key = if key == -37 || (cfg!(czc) && key == settings::BUILD_CZC) {
            let build = key == settings::BUILD_CZC;
            if build && (file.busy() || !e.doc.text.is_instance(&e.saved)) {
                msg = "Save before Build (Ctrl+S)";
                continue;
            }
            draw(&mut e, &file.path, if build { "Build" } else { "Preview" }, &mut frame, from_zclaw);
            #[cfg(inlays)]
            if build { frame.hints.clear(); }
            match preview(&e, &file.path, build) {
                Ok(true) => -1,
                Ok(false) => continue,
                Err(why) => { msg = why; continue; }
            }
        } else { key };
        #[cfg(zclaw)]
        if key == -39 {
            extern "C" {
                fn cz_zclaw_from_editor(path: *const core::ffi::c_char) -> bool;
            }
            if file.busy() || e.ime.pending() || !e.doc.text.is_instance(&e.saved) {
                msg = "Save changes first (Ctrl+S)";
            } else if let Ok(path) = alloc::ffi::CString::new(file.path.as_str()) {
                // Only the local path is retained. No buffer is sent to the agent.
                if unsafe { cz_zclaw_from_editor(path.as_ptr()) } {
                    return;
                }
                msg = "ZClaw busy or unavailable";
            }
            continue;
        }
        let d = &mut e.doc;
        let at = d.at;
        if (-14..=-9).contains(&key) {
            if shift != 0 {
                d.anchor.get_or_insert(at);
            } else {
                d.anchor = None;
            }
        }
        match key {
            -1 => {
                if file.busy() || !e.doc.text.is_instance(&e.saved) || e.ime.pending() {
                    let ptr = Box::into_raw(Box::new(Draft { editor: e, file }));
                    let old = DRAFT.swap(ptr, Ordering::AcqRel);
                    if !old.is_null() {
                        unsafe { drop(Box::from_raw(old)) }
                    }
                }
                return;
            }
            #[cfg(typescript)]
            -36..=-30 if is_ts(&file.path) => {
                use check::Action::*;
                msg = match key {
                    -30 => check.start(d, Hover),
                    -31 => check.start(d, Definition),
                    -32 => check.start(d, References),
                    -33 => check.start(d, Symbols),
                    -34 => check.start(d, Complete),
                    _ => check.next(d, key == -36),
                }
            }
            #[cfg(not(node))]
            -37 => msg = "Open a .c file (TinyGL)",
            -30 if sketch::is_c(&file.path) => msg = report.explain(d),
            -34 if sketch::is_c(&file.path) => msg = report.complete(&mut e),
            -4 if sketch::is_c(&file.path) => {
                if let Err(note) = report.start(&mut e, &file.path, false) {
                    msg = note;
                }
            }
            -29 if is_ts(&file.path) || sketch::is_c(&file.path) => {
                if let Some(span) = &frame.error {
                    d.at = span.start;
                    d.anchor = None;
                }
            }
            -4 if is_ts(&file.path) => {
                #[cfg(typescript)]
                {
                    msg = check.start(d, check::Action::Check);
                }
                #[cfg(not(typescript))]
                {
                    msg = "Build with --oxide";
                }
            }
            -3 | -21 | -22
                if is_ts(&file.path) || is_js(&file.path) || sketch::is_c(&file.path) => msg = "Markdown only",
            -3 => e.source = !e.source,
            -4 => e.toggle(),
            -5 | -6 => e.history(key == -6),
            #[cfg(czgitfs)]
            -38 if file.path.starts_with("/wt/") => {
                msg = if file.busy() {
                    "Wait for save to finish"
                } else if !e.doc.text.is_instance(&e.saved) {
                    "Save changes first (Ctrl+S)"
                } else {
                    let Some(note) = storage::git(&e, &file.path) else { return };
                    note
                };
            }
            -8 | -24 | -25 | -38 if file.busy() => msg = "Wait for save to finish",
            -7 | -23 => msg = file.save(&e, key == -23).unwrap_or_else(|err| err),
            -24 | -25 | -38 => {
                if !e.doc.text.is_instance(&e.saved) {
                    msg = "Save changes first (Ctrl+S)";
                    continue;
                }
                let next = if key == -24 {
                    Ok(Some(blank()))
                } else {
                    storage::pick(key == -38)
                };
                match next {
                    Ok(Some(mut draft)) => {
                        draft.editor.clipboard = core::mem::take(&mut e.clipboard);
                        e = draft.editor;
                        file = draft.file;
                    }
                    Ok(None) => {}
                    Err(err) => msg = err,
                }
            }
            -26 | -27 => {
                if key == -27 && !d.range().is_empty() {
                    let selected = d.text.byte_slice(d.range());
                    if selected != query.as_str() {
                        query = selected.into();
                    }
                } else if key == -26 || query.is_empty() {
                    let Some(input) = storage::prompt(c"Find", c"Text to find") else {
                        continue;
                    };
                    query = input;
                }
                msg = if d.find_next(&query) {
                    "Ctrl+G Next match"
                } else {
                    "Not found"
                };
            }
            -8 => return,
            -9 | -10 => d.vertical(key == -10),
            -11 => d.at = d.prev(),
            -12 => d.at = d.next(),
            -13 => d.at = d.start(),
            -14 => d.at = d.end(),
            -15 | -16 => e.delete(key == -15),
            -17 => {
                d.anchor = Some(0);
                d.at = d.text.len_bytes();
            }
            -18 | -19 => e.copy(key == -18),
            -20 => {
                if !e.paste() {
                    msg = "1 MiB limit"
                }
            }
            -21 | -22 => {
                if !e.wrap(if key == -21 { "**" } else { "*" }) {
                    msg = "1 MiB limit"
                }
            }
            _ => {
                if let Some(c) = char::from_u32(key as u32) {
                    if !e.insert(c) {
                        msg = "1 MiB limit"
                    } else {
                        #[cfg(typescript)]
                        if is_ts(&file.path) {
                            check.typing(&e.doc, c, completing);
                        }
                    }
                }
            }
        }
    }
}
