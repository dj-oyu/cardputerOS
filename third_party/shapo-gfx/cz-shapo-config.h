/* CardputerOS ShapoGFX build configuration (Cardputer Zero / CM0).
 *
 * Included with "-include third_party/shapo-gfx/cz-shapo-config.h" by both
 * modules that compile ShapoGFX translation units: third_party/shapo-gfx and
 * gui/shapo.  The format / coordinate macros MUST be identical in every
 * translation unit of the library (they change inline code and struct
 * layout), so they live in this one file instead of per-module -D flags.
 *
 * Choices, per .pi/vc-architecture.md section 6 (ShapoGFX tuning guide):
 *   - RGB565 output only: smaller code, better L1i locality on the CM0.
 *     The panel frame buffer is native-byte-order RGB565.
 *   - ANTI_ALIAS on: the dashboard wants signage-grade rounded shapes.
 *   - UNICODE on: drawString() decodes UTF-8.
 *   - LVGL fonts off: the bundled GFXfont (Adafruit layout) fonts are used.
 *   - Skeletal animation enabled for Canvas poseRig. Text effects off.
 *   - FPU_SQRT off: the portable integer isqrt seeds ellipse AA coverage
 *     (deterministic pixels); the renderers still use sqrtf for lengths.
 *   - PIE / RP2 paths are ESP32-only and stay auto-off; pinned explicitly.
 */
#pragma once

/* ---- pixel formats: native RGB565 only ---------------------------------- */
#define SHAPOGFX_FORMAT_GRAY1 0
#define SHAPOGFX_FORMAT_RGB444 0
#define SHAPOGFX_FORMAT_ARGB4444 0
#define SHAPOGFX_FORMAT_RGB565_SWAPPED 0
#define SHAPOGFX_FORMAT_RGB565 1

/* Desktop windows are drawn in physical pixels: a 4K monitor needs 12 bits
 * (max 4095; the LCD alone would fit in 9). */
#define SHAPOGFX_COORD_BITS 12

/* ---- 2D renderer -------------------------------------------------------- */
#define SHAPOGFX2D_TRANSFORM 1   /* affine transforms stay available */
#define SHAPOGFX2D_BLEND 1       /* alpha blending for HUD overlays */
#define SHAPOGFX2D_COLOR_KEY 1
#define SHAPOGFX2D_ANTIALIAS 1   /* anti-aliased round rects / ellipses / arcs */
#define SHAPOGFX2D_UNICODE 1     /* UTF-8 text */
#define SHAPOGFX2D_LVGL_FONT 0
#define SHAPOGFX2D_LVGL_FONT_COMPRESSED 0
#define SHAPOGFX2D_TEXT_EFFECT 0
#define SHAPOGFX2D_RIG 1
#define SHAPOGFX2D_STACK_DEPTH 4
#define SHAPOGFX2D_FPU_SQRT 0
#define SHAPOGFX_PIE 0
