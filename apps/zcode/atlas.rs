//! Immutable, build-time trusted glyph masks. No runtime font parser.
use super::*;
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
        if alpha != 0 && (13..157).contains(&yy) {
            unsafe { cz_gfx_pixel(left + i % w, yy, mix(fg, bg, alpha as u32)) }
        }
    }
}
