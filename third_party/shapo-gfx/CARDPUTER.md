# Vendored ShapoGFX (subset) - CardputerOS notes

Upstream: https://github.com/shapoco/shapo-gfx, ShapoGFX 1.27.0 (see
`include/shapoco/gfx2d/version.hpp`), MIT licence (the `LICENSE` file covers
the library and lists the third-party notices inside it: Adafruit gfxfont.h
BSD-3, lv_font_conv template MIT, DejaVu Bitstream Vera + public-domain
changes, ShapoFont BSD-2).  Registered in third_party/README.md.

This tree is vendored from `tools/cache/ref/shapo-gfx` (offline clone).  The
**subset** we keep:

| Kept | Why |
|---|---|
| `include/shapoco/gfx2d/*.hpp/.h` (minus `fonts.hpp`, `lvfonts.hpp`, `surface_alloc.hpp`) | API + POD surfaces; `surface_alloc.hpp` would pull `std::unique_ptr` / heap allocation, which CardputerOS does not need (apps hand their own static buffers to `makeSurface`). |
| `include/shapoco/gfx2d/font/ShapoSansMono_s08c07.h`, `ShapoSansP_s12c09a01w02.h`, `ShapoSansP_s21c16a01w03.h` | GFXfont data used by gui/shapo (printable ASCII 0x20..0x7E). |
| `src/gfx2d/graphics2d.cpp shapes.cpp images.cpp vg.cpp lvfont.cpp internal.hpp arch.hpp` | The 2D renderer: state/target/primitives/text (`graphics2d`), ellipses/arcs/polygons (`shapes`), glyph and image blits (`images`), anti-aliased fills/strokes (`vg`), LVGL-font stub TU (`lvfont`, macro off). |
| `include/shapoco/gfx3d/{gfx3d,math3d,scalar,shader}.hpp`, `src/gfx3d/{gfx3d,shapes}.cpp`, `src/gfx3d/arch/` | The software 3D renderer with custom shaders. **Not in the kernel** (`exclude` in `module.json`): a user app compiles the two `.cpp` files into itself, see `userapps/shaderlab/app.json`. |
| `src/common/arch_detect.hpp intmath.hpp pie.hpp` | Portable architecture layer; the only inline asm in the library is ESP32 PIE (auto-off on AArch64). |

Excluded upstream files (nothing here references them while our config macros
say off - see `cz-shapo-config.h`):

* `src/gfx3d/scene.cpp` (static scenes) and `stream.cpp` (strip streaming); the
  `gfx2d/rig.hpp` header is kept so the optional paths still compile if a
  future build flips `SHAPOGFX2D_RIG`,
* `src/gfx2d/rig.cpp` (skeletal animation), `inflate.cpp` (compressed
  textures), `text_effect.cpp`, `src/gfx2d/font/*.cpp` (LVGL font data),
* `include/shapoco/gfx2d/fonts.hpp`, `lvfonts.hpp`, `surface_alloc.hpp`,
* `bin/` conversion tools, `docs/`, `spec/`, tests, ESP-IDF/LVGL glue.

Build: `third_party/shapo-gfx/module.json` compiles the five `.cpp` files
with the C++ path of `tools/build.py` (`$(CROSS)g++ -std=c++17
-fno-exceptions -fno-rtti ...`, standard headers from `include/cpp`).  All
ShapoGFX configuration lives in the single `-include`ed `cz-shapo-config.h`
so every translation unit agrees on the format/coordinate macros.

Rendering policy on CardputerOS (`.pi/vc-architecture.md` section 6): draw
into cacheable RAM (the frame buffer or app strip/surface buffers) and never
into the non-cacheable DMA pool; ShapoGFX itself never allocates.
