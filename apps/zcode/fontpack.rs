//! Host-only, uses the editor's existing rasterizer. No font files are checked in.
use std::{collections::BTreeSet, env, fs};
use zc_font::{FontConfig, Fonts, RasterMode, TextStyle};

fn main() {
    let cfg = FontConfig::default();
    assert!(
        cfg.available(),
        "Install the zcode fonts before generating the glyph atlas"
    );
    let mut fonts = Fonts::load(&cfg, RasterMode::Inline).unwrap();
    assert!(fonts.warnings().is_empty(), "{:?}", fonts.warnings());
    let mut chars: BTreeSet<char> = (' '..='~').chain("•…　".chars()).collect();
    let src = fs::read_to_string("gui/gfx/fonts/font_ja12.c").unwrap();
    for s in src
        .split_once("_ext_cp[")
        .unwrap()
        .1
        .split_once("};")
        .unwrap()
        .0
        .split(|c: char| c == ',' || c.is_whitespace())
    {
        if let Some(hex) = s.strip_prefix("0x") {
            chars.insert(char::from_u32(u32::from_str_radix(hex, 16).unwrap()).unwrap());
        }
    }
    assert!(chars.len() > 3300);
    let styles = [
        TextStyle::sans(8.5),
        TextStyle::mono(9.0),
        TextStyle::sans(13.).bold(),
        TextStyle::sans(10.5).bold(),
        TextStyle::sans(8.5).bold(),
        TextStyle::sans(8.5).italic(),
    ];
    // Sorted 8-byte records (style + scalar, absolute offset) followed by masks.
    let count = styles.len() * chars.len();
    let mut data = vec![0u8; 4 + count * 8];
    data[..4].copy_from_slice(&(count as u32).to_le_bytes());
    let mut i = 4;
    for (style, st) in styles.iter().enumerate() {
        for &ch in &chars {
            let g = fonts.glyph(ch, st).unwrap();
            let key = ((style as u32) << 21) | ch as u32;
            let off = data.len() as u32;
            data[i..i + 4].copy_from_slice(&key.to_le_bytes());
            data[i + 4..i + 8].copy_from_slice(&off.to_le_bytes());
            i += 8;
            data.extend([
                g.width as u8,
                g.height as u8,
                g.left as u8,
                g.top as u8,
                g.advance as u8,
            ]);
            for pair in g.data.chunks(2) {
                data.push((pair[0] & 0xf0) | (pair.get(1).copied().unwrap_or(0) >> 4));
            }
        }
    }
    fs::write(env::args().nth(1).unwrap(), data).unwrap();
}
