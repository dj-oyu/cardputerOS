#[path = "layout.rs"]
mod layout;
#[path = "storage.rs"]
mod storage;
use super::*;
use alloc::{boxed::Box, format, vec};
use core::alloc::{GlobalAlloc, Layout};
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
    fn cz_zcode_text(x: i32, y: i32, p: *const u8, n: usize, fg: u16, bg: u16, tiny: i32) -> i32;
    fn cz_gfx_fill_rect(x: i32, y: i32, w: i32, h: i32, c: u16);
    fn cz_gfx_present();
    fn cz_time_us() -> u64;
    fn cz_yield();
    #[cfg(atlas)]
    fn cz_gfx_pixel(x: i32, y: i32, c: u16);
    fn cz_gfx_text_width_n(p: *const u8, n: usize, font: *const u8) -> i32;
    static cz_font_8x16: u8;
}
struct Heap;
unsafe impl GlobalAlloc for Heap {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        cz_memalign(l.align().max(32), l.size())
    }
    unsafe fn dealloc(&self, p: *mut u8, _: Layout) {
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
const GREEN: u16 = 0x670f;

fn fill(x: i32, y: i32, w: i32, h: i32, c: u16) {
    unsafe { cz_gfx_fill_rect(x, y, w, h, c) }
}
fn text(x: i32, y: i32, s: &str, fg: u16, bg: u16, tiny: bool) -> i32 {
    unsafe { cz_zcode_text(x, y, s.as_ptr(), s.len(), fg, bg, tiny as i32) }
}
fn width(s: &str) -> i32 {
    unsafe { cz_gfx_text_width_n(s.as_ptr(), s.len(), &cz_font_8x16) }
}

fn draw(e: &mut Editor, path: &str, msg: &str) {
    let d = &e.doc;
    let row = d.text[..d.at].bytes().filter(|&b| b == 10).count();
    let col = d.text[d.start()..d.at].chars().count();

    fill(0, 0, 320, 170, BG);
    fill(0, 0, 320, 13, ACTIVE);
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
    fill(0, 0, tab, 13, BG);
    fill(0, 0, tab, 1, BLUE);
    if title.is_ascii() {
        let offset = title.len().saturating_sub(30);
        text(6, 3, &title[offset..], FG, BG, true);
    } else {
        let mut x = 4;
        for c in title.chars() {
            if x > 180 {
                break;
            }
            x = text(x, -1, c.encode_utf8(&mut [0; 4]), FG, BG, false);
        }
    }
    if d.text != e.saved {
        fill(tab - 12, 5, 4, 4, CODE)
    }
    text(
        244,
        3,
        if e.source { "SOURCE" } else { "PREVIEW" },
        BLUE,
        ACTIVE,
        true,
    );
    text(212, 3, e.ime.label(), GREEN, ACTIVE, true);
    layout::document(e, row);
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
    fill(0, 157, 320, 13, BAR);
    text(
        5,
        160,
        &format!("Ln {}  Col {}", row + 1, col + 1),
        0xffff,
        BAR,
        true,
    );
    text(
        116,
        160,
        if !msg.is_empty() {
            msg
        } else if e.ime.pending() {
            "Space Convert  Enter OK  Esc"
        } else if !e.ime.label().is_empty() {
            "Shift Read  q Kana  l ASCII"
        } else {
            "^O Open  ^N New  ^S Save  ^F Find"
        },
        0xffff,
        BAR,
        true,
    );
    unsafe { cz_gfx_present() }
}

fn blank() -> Draft {
    Draft {
        editor: Editor::new("", false),
        file: storage::File::default(),
    }
}

#[no_mangle]
pub extern "C" fn cz_zcode_run() {
    let ptr = DRAFT.swap(core::ptr::null_mut(), Ordering::AcqRel);
    if !ptr.is_null() {
        // swap takes exclusive ownership of the Box left by edit().
        let draft = unsafe { Box::from_raw(ptr) };
        edit(*draft, "Restored draft   Ctrl+S Save");
        return;
    }
    match storage::open("/sd/zcode.md", true) {
        Ok(draft) => edit(draft, ""),
        Err(reason) => {
            let mut msg = reason;
            loop {
                fill(0, 0, 320, 170, BG);
                text(8, 54, "Cannot open /sd/zcode.md", CODE, BG, false);
                text(8, 78, msg, FG, BG, true);
                text(
                    8,
                    103,
                    "Ctrl+O Open   Ctrl+N New   Esc Close",
                    BLUE,
                    BG,
                    true,
                );
                unsafe { cz_gfx_present() }
                match unsafe { cz_zcode_wait(&mut 0) } {
                    -1 | -8 => return,
                    -24 => return edit(blank(), ""),
                    -25 => match storage::pick() {
                        Ok(Some(draft)) => return edit(draft, ""),
                        Err(e) => msg = e,
                        _ => {}
                    },
                    _ => {}
                }
            }
        }
    }
}

fn edit(draft: Draft, mut msg: &'static str) {
    let Draft {
        editor: mut e,
        mut file,
    } = draft;
    let mut query = String::new();
    let mut shift = 0u8;
    let mut leaving = false;
    loop {
        draw(&mut e, &file.path, msg);
        let key = unsafe { cz_zcode_wait(&mut shift) };
        msg = "";
        if key != -8 {
            leaving = false
        }
        match e.ime.feed(key, storage::lookup) {
            ime::Action::Update => continue,
            ime::Action::Notice(s) => {
                msg = s;
                continue;
            }
            ime::Action::Insert(s) => {
                if !e.put(&s) {
                    msg = "16 KiB limit"
                }
                continue;
            }
            ime::Action::Pass => {}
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
                if e.doc.text != e.saved || e.ime.pending() {
                    let ptr = Box::into_raw(Box::new(Draft { editor: e, file }));
                    let old = DRAFT.swap(ptr, Ordering::AcqRel);
                    if !old.is_null() {
                        unsafe { drop(Box::from_raw(old)) }
                    }
                }
                return;
            }
            -3 => e.source = !e.source,
            -4 => e.toggle(),
            -5 | -6 => e.history(key == -6),
            -7 | -23 => msg = file.save(&mut e, key == -23).unwrap_or_else(|err| err),
            -24 | -25 => {
                if e.doc.text != e.saved {
                    msg = "Save changes first (Ctrl+S)";
                    continue;
                }
                let next = if key == -24 {
                    Ok(Some(blank()))
                } else {
                    storage::pick()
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
                    query = d.text[d.range()].into();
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
            -8 => {
                if leaving || d.text == e.saved {
                    return;
                }
                leaving = true;
                msg = "Esc again: discard   Ctrl+S Save"
            }
            -9 | -10 => d.vertical(key == -10),
            -11 => d.at = d.prev(),
            -12 => d.at = d.next(),
            -13 => d.at = d.start(),
            -14 => d.at = d.end(),
            -15 | -16 if !d.range().is_empty() => {
                e.put("");
            }
            -15 => {
                let prev = d.prev();
                e.replace(prev, at, "", prev);
            }
            -16 => {
                let end = d.next();
                e.replace(at, end, "", at);
            }
            -17 => {
                d.anchor = Some(0);
                d.at = d.text.len();
            }
            -18 | -19 => e.copy(key == -18),
            -20 => {
                if !e.clipboard.is_empty() && !e.put(&e.clipboard.clone()) {
                    msg = "16 KiB limit"
                }
            }
            -21 | -22 => {
                if !e.wrap(if key == -21 { "**" } else { "*" }) {
                    msg = "16 KiB limit"
                }
            }
            _ => {
                if let Some(c) = char::from_u32(key as u32) {
                    if !e.insert(c) {
                        msg = "16 KiB limit"
                    }
                }
            }
        }
    }
}
