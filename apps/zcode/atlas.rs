//! Immutable, build-time trusted glyph masks. No runtime font parser.
use super::*;
use core::ffi::c_char;
use core::sync::atomic::AtomicBool;

static SMOOTH: AtomicBool = AtomicBool::new(true);
const KEY: &core::ffi::CStr = c"zcode.font_aa";
extern "C" {
    fn cz_zcode_bitmap(cp: u32, x: i32, y: i32, fg: u16, paint: i32) -> i32;
    fn cz_setting_get_int(key: *const c_char, default_value: i32) -> i32;
    fn cz_setting_set_int(key: *const c_char, value: i32) -> i32;
    fn cz_settings_save() -> i32;
}

pub(super) fn load_setting() {
    SMOOTH.store(
        unsafe { cz_setting_get_int(KEY.as_ptr(), 1) } != 0,
        Ordering::Relaxed,
    );
}

pub(super) fn smooth() -> bool {
    SMOOTH.load(Ordering::Relaxed)
}

pub(super) fn set(on: bool) -> &'static str {
    if smooth() == on {
        return "";
    }
    SMOOTH.store(on, Ordering::Relaxed);
    if unsafe { cz_setting_set_int(KEY.as_ptr(), on as i32) != 0 || cz_settings_save() != 0 } {
        return "Font changed (not saved)";
    }
    ""
}

pub(super) fn sample(x: i32, y: i32, s: &str, fg: u16, bg: u16, on: bool) {
    let mut pen = x;
    for c in s.chars() {
        draw(c, 1, pen, y, fg, bg, 0..170, on);
        pen += measure(c, 1, on);
    }
}
static DATA: &[u8] = include_bytes!(env!("ZCODE_FONT"));
fn word(i: usize) -> usize {
    u32::from_le_bytes(DATA[i..i + 4].try_into().unwrap()) as usize
}
fn lookup(ch: char, style: usize) -> Option<&'static [u8]> {
    let key = (style << 21) | ch as usize;
    let (mut l, mut r) = (0, word(0));
    while l < r {
        let mid = (l + r) / 2;
        let pos = 4 + mid * 8;
        match word(pos).cmp(&key) {
            core::cmp::Ordering::Less => l = mid + 1,
            core::cmp::Ordering::Greater => r = mid,
            core::cmp::Ordering::Equal => return Some(&DATA[word(pos + 4)..]),
        }
    }
    None
}

pub(super) fn advance(ch: char, style: usize) -> i32 {
    measure(ch, style, smooth())
}

fn measure(ch: char, style: usize, on: bool) -> i32 {
    if !on {
        return unsafe { cz_zcode_bitmap(ch as u32, 0, 0, 0, 0) };
    }
    lookup(ch, style).map_or(10, |g| g[4] as i32)
}

fn mix(fg: u16, bg: u16, a: u32) -> u16 {
    let channel = |shift: u32, mask: u32| {
        let f = (fg as u32 >> shift) & mask;
        let b = (bg as u32 >> shift) & mask;
        (((f * a + b * (15 - a) + 7) / 15) << shift) as u16
    };
    channel(11, 31) | channel(5, 63) | channel(0, 31)
}

pub(super) fn paint(ch: char, style: usize, x: i32, y: i32, fg: u16, bg: u16) {
    draw(ch, style, x, y, fg, bg, 13..157, smooth());
}

pub(super) fn label(ch: char, x: i32, y: i32, fg: u16, bg: u16) {
    draw(ch, 1, x, y, fg, bg, 0..170, smooth());
}

fn draw(
    ch: char,
    style: usize,
    x: i32,
    y: i32,
    fg: u16,
    bg: u16,
    clip: core::ops::Range<i32>,
    smooth: bool,
) {
    if !smooth {
        unsafe { cz_zcode_bitmap(ch as u32, x, y, fg, 1) };
        return;
    }
    let Some(g) = lookup(ch, style) else {
        fill(x, y + 2, 8, 9, DIM);
        fill(x + 1, y + 3, 6, 7, bg);
        return;
    };
    let w = g[0] as i32;
    let left = x + g[2] as i8 as i32;
    let top = y + [9, 9, 13, 11, 9, 9][style] - g[3] as i8 as i32;
    for i in 0..w * g[1] as i32 {
        let b = g[5 + i as usize / 2];
        let alpha = if i % 2 == 0 { b >> 4 } else { b & 15 };
        let yy = top + i / w;
        if alpha != 0 && clip.contains(&yy) {
            let color = mix(fg, bg, alpha as u32);
            unsafe { cz_gfx_pixel(left + i % w, yy, color) }
        }
    }
}
