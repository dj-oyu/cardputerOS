# font: scalable fonts (FreeType)

Paths: `gui/font/**`, `include/cz/vfont.h`, `third_party/freetype/**` (vendored, see below),
`tools/freetype.py`.

## What it is

On the 320x170 LCD every app draws with the bitmap fonts of `gui/gfx` (1:1 pixels). On the HDMI
desktop a window has 2, 3 or more physical pixels per logical pixel (`scale`, see gui.md), and scaled
bitmap fonts look blocky. There `gui/gfx` asks this module for real outlines at the physical size:

* **Bitmap text in a scaled window** (`cz_gfx_text` and everything built on it). Each character keeps
  its bitmap cell (`adv x height` logical pixels), so layouts do not move; the glyph inside the cell is
  rendered by FreeType. The size is the largest one whose advance fits the cell and whose ink (cap
  height of "H" + descender of "g") fits its height. Box drawing, block elements and braille keep their
  bitmaps, scaled, because they must tile. A code point no face has falls back to the bitmap glyph.
* **Proportional text** (`cz_gfx_vtext*`, for the window manager's title bars, task bar and menu):
  advance widths and kerning-free 26.6 pen positions at physical resolution.

Faces (in `/sd/system/fonts/`, read into RAM on first use with `FT_New_Memory_Face`):

| Role | File | Used for |
|---|---|---|
| `CZ_VFONT_MONO` | `DejaVuSansMono.ttf` | the bitmap fonts' cells (UI, terminal) |
| `CZ_VFONT_SANS` | `DejaVuSans.ttf` | `cz_gfx_vtext` |
| `CZ_VFONT_SANS_BOLD` | `DejaVuSans-Bold.ttf` (else Sans) | window titles |
| `CZ_VFONT_CJK` | setting `font.cjk` (a file name in the folder or an absolute path), else the first other `.ttf`/`.otf`/`.ttc` in the folder, by name | code points the others lack (CJK); the Web app draws all its text with it ([web.md](web.md)). Not installed by default: copy one (for example a Noto Sans CJK or M+ face, OFL/permissive) to the folder. |

`tools/fetch_firmware.py` downloads DejaVu 2.37 (pinned, SHA-256 checked; group `fonts`) and
`tools/mkimage.py` puts the three faces and their licence in `/system/fonts/` on the card. Without the
files everything still works with scaled bitmap fonts.

## Rendering

* FreeType 2.13.3, the TrueType bytecode interpreter v40 (hinting as in current Linux desktops), CFF,
  the smooth (8-bit) rasteriser. Embedded bitmaps are allowed; colour glyphs, SVG, zlib/bzip2/PNG,
  variation fonts, the auto-hinter and Type 1 are left out (`gui/font/port/cz_ftoption.h`,
  `cz_ftmodule.h`). 214 KB of code and 76 KB of read-only data in the kernel image.
* **Render stack.** Every FreeType call that sizes, hints or rasterises runs on a private 48 KiB
  stack, in the calling thread (`cz_call_on_stack`, kernel.md): the gray rasteriser keeps a 16 KiB cell
  pool on its stack, more than some drawing threads have (`term-render` 8 KiB). FreeType never blocks,
  so a text draw that needs a new glyph still runs to the end without giving up the CPU, and the window
  it draws into cannot be freed half way. The stack is filled with a pattern; `font` shows the deepest
  use (18 KiB measured) and an overwritten bottom word panics.
* **Glyph cache.** 8-bit coverage bitmaps in a 2048-bucket hash keyed by (face, code point, pixel
  size), at most `font.cache_kb` KiB (default 2048). When it is full it is emptied and refills with
  what is drawn next (a UI draws a small set). Glyph pointers stay valid until the caller blocks or
  calls into the module again.
* **Cost.** On the device (1 GHz A53) the first frame of a 1080p desktop takes ~90 ms, mostly
  rasterising; afterwards almost every glyph is a cache hit. `font test Hello 26`: 286 us in QEMU.

## Settings

| Key | Default | |
|---|---|---|
| `font.vector` | 1 | 0: scaled bitmap fonts only (no FreeType at all) |
| `font.cache_kb` | 2048 | glyph cache budget |
| `font.cjk` | (empty) | the CJK face, see above |

## Shell

`font` (faces, cache statistics), `font test TEXT [PX]` (render with the Sans face and time it),
`font reload` (forget faces and glyphs; they are opened again when used, e.g. after copying a new
CJK face).

## FreeType sources

`python3 tools/freetype.py update` downloads `freetype-2.13.3.tar.xz` from download.savannah.gnu.org
into `tools/cache/freetype/` (pinned SHA-256; the files were also compared with the GitHub tag
`VER-2-13-3`) and copies the public headers, `src/{base,sfnt,truetype,cff,psaux,pshinter,psnames,smooth}`
and the licences (`LICENSE.TXT`, `FTL.TXT`) into `third_party/freetype/`, plus `CARDPUTER.json` with
the version and the hash. `tools/freetype.py check` compares the tree with the archive. No upstream
build files are used: `gui/font/module.json` lists the single-file module sources (`ftbase.c`,
`truetype.c`, `sfnt.c`, ...) and sets `FT_CONFIG_OPTIONS_H` / `FT_CONFIG_MODULES_H` to our headers.
FreeType is used under the FreeType License (FTL, BSD-style with an advertising credit; see
`third_party/README.md`).

## Tests

* `sh tests/host/gui/run.sh` covers the gfx side with a mock module: cell placement, the fallback to
  bitmap glyphs, box drawing staying bitmap, measuring (`test_scaled`).
* The HDMI desktop tests and screenshots (`-k desktop`, gui.md) draw every UI font through FreeType.
* Real device: DejaVu text in windows at scale 2 and 3, title bars, the menu (HDMI capture).

## Not tested / limitations

* No CJK face has been tried on the HDMI desktop yet (none is installed by default); BIZ UDGothic works in the Web app.
* No sub-pixel (LCD) rendering, no kerning, no ligatures or complex shaping (no HarfBuzz): Latin,
  Greek, Cyrillic and CJK are fine; Arabic or Indic scripts are not shaped.
* `font reload` while an app is drawing text is only safe because threads are cooperative; it is a
  debugging command.
