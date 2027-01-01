# web: the Web app

Paths: `lib/web/**`, `lib/oxide/page.rs`, `tools/web_engine.py`, `tests/host/web/`, `tests/integration/test_web.py`.
Only in kernels built with `--web`; the default build has none of it.

## What it is

HTML, CSS, layout and painting are the packages `base dom html css fonts layout paint raster` of
[blood-browser](https://github.com/context-dot-dev/blood-browser) (MIT), written in Blood and compiled to a
static library. Its JavaScript engine, its web APIs, network and TLS code are not used: HTTP(S) is `net/tls`, and
scripts run in the kernel's own quickjs-oxide when it is built in (`--oxide`). Without it pages are shown without scripts.

```sh
python3 tools/web_engine.py build       # Linux x86-64 or WSL, clang 18+ -> build/web-engine/czweb.a
python3 tools/build.py -B build/<task> --strict --web build/web-engine/czweb.a            # no scripts
python3 tools/build.py -B build/<task> --strict --web build/web-engine/czweb.a --oxide    # with scripts (lib/oxide/SHELL.md)
```

`web_engine.py` downloads the Blood compiler 0.0.21 (pinned SHA-256) and the sources (pinned commit) into
`tools/cache/web-engine` and **runs that compiler on the host**: the one exception to rule 4 of AGENTS.md. The library
adds about 7 MB to the kernel image, 4 MB of it dictionaries and tables.

## Files

| File | What |
|---|---|
| `blood/session.blood` | `czweb_session()`: the page, its styles, boxes and fonts live on its stack; it asks the `Host` functions for work |
| `blood/dom.blood` | the operations scripts ask for, and the new layout after them |
| `blood/again.blood` | layout after a change: the lightest of three ways |
| `blood/canvas.blood` | canvas 2D: draws the list of commands of `canvas.js`; paths, inks, text, pictures |
| `blood/sheets.blood` | style sheets with their imports, in cascade order |
| `blood/pictures.blood` | `data:`, SVG files, pictures of styles, sprites, limits |
| `blood/frames.blood` | `<iframe>`: a box with the name of its site, and the link to its content |
| `blood/floats.blood` | where fixed and sticky boxes go, and key H |
| `layer.c` | a WebGL picture as a layer of the display, with what the page has above it |
| `blood/slides.blood` | boxes and pages that are wider than what one sees, keys J and L |
| `blood/webfonts.blood` | `@font-face`: which fonts a page wants, loading them |
| `blood/surface.blood` | what a canvas is drawn on, and the only code that puts its pixels there |
| `font.c` | the kernel's bitmap fonts as TrueType files for the renderer (0.3 s of work at the first page, on a worker core: `cz_away()`) |
| `page.js` | `window`, `document`, events and timers, in JavaScript |
| `forms.js`, `forms.c`, `blood/forms.blood` | form controls: interfaces and events for scripts; keys, lists and the input method of the app; their state and the encodings |
| `load.c`, `loads.js`, `blood/loading.blood` | several requests at once, `fetch()` as events; what a page will need |
| `save.c`, `strips.c`, `blood/save.blood` | the page as a file: Markdown, JPEG |
| `read.c` | a page read without a window: `cz_web_read()` (`include/cz/web.h`), `web read` |
| `ask.c` | key A: a question to ZClaw about the page |
| `csp.c` | Does a `Content-Security-Policy` allow `eval()`?; portable |
| `plain.c` | Markdown shortened for a model; which addresses are private; portable |
| `cache.c`, `cachefile.c` | HTTP cache: rules (portable), and its files on the card |
| `imports.c` | finds the static imports of a module; portable |
| `cookies.c` | cookie jar, sites and referrers; portable |
| `beside.c`, `side.c` | the scripts on a core of their own; the queue between them and core 0 |
| `prof.c` | setting `web.profile`: where the time of scripts goes |
| `state.c`, `state.js` | cookies and storage on the card, pages visited; requests, `history`, `location`, `Storage` for scripts |
| `apis.js`, `blood/apis.blood` | document methods, `matchMedia`, `CSS`, observers, and the parts below when they are first used |
| `ranges.js`, `window.js`, `intl.js` | ranges, walkers, `DOMParser`; rarer window APIs; `Intl` in English and Japanese |
| `sheets.js` | style sheets as scripts see them: `styleSheets`, `sheet`, rules, `new CSSStyleSheet()`, `adoptedStyleSheets` |
| `canvas.js` | `CanvasRenderingContext2D`, `Path2D`, `ImageData`, and the pictures scripts load |
| `webgl.js` | `WebGLRenderingContext` and `WebGL2RenderingContext`: names, objects and arguments; collects commands for `gl.c` |
| `gl.c` | runs those commands on the kernel's WebGL C API (`gui/webgl`) and puts the picture on the canvas |
| `js.c` | the thread `webjs` (1 MB stack): all that `page.js` can call, the limits, and the news for the app |
| `../oxide/page.rs` | the engine and its event loop |
| `../oxide/page_gl.rs` | the short way for the uniform calls of WebGL |
| `engine.c` | the thread `web` (2 MB stack) that runs the session, the `czweb_*` functions it calls, the view it leaves for the app |
| `fetch.c` | addresses: `http(s)`, `file:///sd/...`, `web:start`; what is no HTML (text, pictures) gets some around it |
| `web.c` | the app: keys, mouse, history, choice of links, the shell command `web` |
| `posix.c` | what the Blood runtime wants from a libc: mostly refusals, and its heap |

**One call per browser.** Blood objects cannot be given to C, so control is turned around: the session calls
`czweb_next()`, which waits for the app. Commands: open, draw at an offset, load the pictures, find a fragment. Scrolling only
paints; choosing a link only copies the last picture and draws a frame on it.

**The screen.** `web_screen` (`WEB_W`, `WEB_H`) is what of a page is shown at once: 320x147 on the LCD, and on a monitor what the maximised window has room for (960x479 at 1080p).
All numbers between the renderer, the app and the scripts are pixels of the page. `web_screen.dots` says how many pixels of the monitor each has: only the painter knows it (`Screen.dots`), so text and pictures are
finer there. `devicePixelRatio` and media queries say 1, as canvases of twice the size would take four times as long. `web.sharp=0` paints one dot for each pixel and enlarges that. On the device cubictime.ru (a WebGL page) makes 3.6 frames a second in the maximised window, 5.2 with `web.sharp=0`: its picture of 512x255 is enlarged to 1920x958 by the painter, and the scripts wait for that.
When the window has another size (`fit()`, after every event), `WEB_OP_SIZE` keeps the page with its scripts, asks its style sheets again and lays it out anew; the first link in sight stays where it was. Scripts get `resize`,
and `change` of the media queries they listen to. The page is only in the window: the LCD has a panel (`lcd()`, `cz_ui_set_lcd_panel`) with title, address, chosen link and place, drawn when one of these changes.
Scrolling by keys and the wheel moves the frame and paints only the rows that come into sight (`web_engine_draw()`), unless a box that moves sideways is in sight, as the place of its bar depends on the screen. Test: `web.hdmi`.

**WebGL as a layer** (`layer.c`, setting `web.layers`, only on a monitor). After three pictures of WebGL without any other change of the page, they do not go through the renderer any more:
`web_gl` copies each into one of three small buffers, and the desktop shows that enlarged by the HVS (`cz_ui_set_over()`, [gui.md](gui.md)). What the page has above the canvas becomes a cover
above it. The painter knows nothing of this: the page is painted with a black canvas and with a white one (`DOM_LAYER` in `blood/canvas.blood`). Where both are equal the canvas is hidden,
and the difference is how much of it shows through. A third picture without the canvas goes below. Making them takes 0.9 s on the device for 1920x958, so each time the page changes, the wait until the next
one doubles, unless the layer lasted for 2 s. The canvas stays in the page if there is another WebGL canvas, it has a `transform`, less than 64 dots of it are seen, or it changes the page outside of its box. Anything else that draws
(`draw_page()`) ends the layer first; the page gets the last picture, and the layer goes with the frame that has it. Test: `web.layer` compares the monitor with and without layers.
**The next frame before the last is drawn** (`go_ahead()` in `js.c`, setting `web.ahead`). While a canvas is a layer and a turn of the scripts did nothing but draw with WebGL, its end goes into the queue to core 0 like a drawing, and the next
turn begins if a timer is due (a `requestAnimationFrame` up to 4 ms early). Core 0 is at most one picture behind. An event, a file, a changed page, or a display that is off end this: the next turn waits as always, so input may come a frame later.
The count of changes that `apis.js` asks for in each turn is answered without a wait if nothing that was posted can change it. On cubictime.ru it gives 4 % only (5.7 to 5.9 fps): its scripts take nearly the whole frame.

With `web.profile=1` the log also says what the V3D did in a frame ("V3D: ...").

**Frames.** What is in an `<iframe>` is not loaded: there is one document and one set of scripts. Its place shows a light box with the host of its address (`show_frames()`
makes the picture when the box is first painted), and `tell_link()` reports it as `K_FRAME`, which the app treats like a link: Enter or a click opens the address as an ordinary page, under
the rules of links. The page's scripts do not hear of the click. An element without an `http(s)` address, with `srcdoc`, hidden, or under 24x12 pixels gets neither box nor link.
Contents that the page hands to the frame with `postMessage` do not come, so such a frame opens as an empty page. Cards that name what they are about in `data-content`, as an escaped `http(s)` address (zenn.dev), show the host
of that address and open it instead (`frame_subject()`, and `press()` in `page.js`). Scripts get no `load` event, `contentWindow` or `contentDocument`. `FRAME` and `EMBED` are not handled.

**Floating boxes.** The page is one long picture and nothing follows the scrolling, so a fixed box covers what is under it where it stands, on the first screen. `settle()` moves such boxes after every
layout: a sticky one stays where the text has it; one with `bottom` but no `top` (cookie notices, bars of buttons) comes after the end of the page, together with what rises above it, one under the other (`Page.dock` is the room they take);
one placed below the screen (`bottom: -100px`, waiting to slide in) is nowhere. The others stay, as a header usually has its room and a dialog wants an answer. Key **H** (`WEB_OP_FRESH` with 1) hides every fixed box of the page and brings them
back. `tree.pins` keeps where the layout had them, and `unsettle()` puts them back before the next one. Not seen: boxes moved off the screen by `transform`, and overlays that are `position: absolute`. A notice or a sheet that a press opens
at the lower edge also goes to the end of the page, and scripts see it there (`getBoundingClientRect()`).

**Sideways.** The layout is that of a screen 320 pixels wide (on a monitor: of the window), and what does not fit goes beyond the edge: tables, `<pre>`, pages of a fixed width. The page moves by the clip it is painted with (`web_engine_left()`),
without a layout; how wide it is comes with every report (`czweb_wide`). `overflow-x: hidden` or `clip` on `<html>` or `<body>` counts as "no wider than the screen", or many pages could be moved to menus that wait beside them.
Boxes with `overflow-x: auto` or `scroll` (`Page.slides`) keep their place in `Page.slid`, by element, as every layout starts at 0: `settle()` puts it back, `unsettle()` takes it out. `WEB_OP_SLIDE` moves one by 80 pixels
(that around the chosen link, or of which most is in sight) or brings an element into sight, and reports the links again. The app moves the page when no box moved. A link outside of its box is reported with a width of 0: Left and Right
find it, a press does not. Boxes do not move up and down, and those with `overflow: hidden` not at all. Fixed boxes stay at their place on the page. For scripts, `scrollX`, `scrollTo()`, `scrollBy()`, `scrollLeft` of the page, `clientX`,
`elementFromPoint()` and `getBoundingClientRect()` follow; `scrollLeft` of a box is always 0, as is what they set it to, and it sends no `scroll` event. Test: `web.sideways`.

When nothing is chosen, Left and Right take the first link in view that fits on the screen, or else the lowest: a higher one is often the whole page, which hears of clicks in it.

**Scripts.** A page with a `<script>` or an `onclick` gets the thread `webjs` with an engine of its own. The document stays in the renderer, which
cannot be entered while it runs, so both threads take turns: `web_engine_dom()` leaves an operation (a number, three numbers, two strings by
pointer) for the renderer's thread and sleeps on a semaphore. That is two thread switches in one address space, with no socket, port or serialized
message: about 12-15 us an operation in QEMU. The app's commands and the scripts' operations wait for each other (`E.turn`).

* The page is parsed and drawn first; then its scripts run: those a browser runs while it reads, then `defer` and modules, then `async`, each in
  the order of the page; then `DOMContentLoaded` and `load`.
* At the end of a turn that changed something the app gets a tick, asks for `WEB_OP_FRESH` (style and layout of what changed) and draws. Timers
  wait until then and while the display is off, so a page cannot run ahead of the screen or keep a sleeping device busy. No timer: no wakeup.
* A click (Enter, mouse) goes to the scripts first. A link is followed if no handler calls `preventDefault()`.
* The style engine is made only when a script first changes the page (on a github.com page it would take 36 MB).

**Speed.** `page.js` remembers what the renderer has said about a node (neighbours, attributes, box, computed values) until something changes it; the comment at `facts` has the rules, and
`specs/speed/same.html` compares remembered answers with fresh ones. A new operation that only reads is slow until it is in `READS`; code that changes the tree or attributes with the bare
`host` must call `placed`, `taken`, `noted` or `moved`. Small blocks of the engine come from slabs that go with the page (`lib/oxide/small.inc`). With `web.profile=1` the log gets
`speed` lines at the load event, at the end and at each `console.timeStamp(NAME)`: time, operations of js.c and the renderer, garbage collections and phases, which can contain each other. It also adds up the time from each stage of a frame to the next (`web_prof_at`, by the clock on the wall).

In code that runs for every node, count the calls: on the device a call of a JavaScript function costs about 1.2 us, an operation of the renderer 5-9 us, a call of the kernel without the renderer 3 us.
So the nodes are found by number in arrays (`known`), `make`, `placed`, `setAttribute` and `getAttribute` have a short way for the usual case, what few nodes need is in the prototype of `Facts`, `PUT_TEXT` says
which text it has made (the next `textContent` then forgets only that one), and `CLONE` sets bit 24 of its answer when the copy has a script in it. A script that has run for 5 ms asks the CPU governor to look
(`cz_pm_work_starts()`, at most every 300 ms), or it would run its first second at the idle clock.

`web.speed` limits the number of operations of the benchmark page. `web.script_seconds` counts the scripts' own time, not that of other threads.

**Shared with `node`.** `TextEncoder`, `TextDecoder`, `crypto`, `AbortSignal`, `structuredClone`, `Headers`, `Request`, `Response`, `Blob`, `File` and
`FormData` are those of `lib/node/sd` (`text-codecs.js`, `web-crypto.js`, `web-events.js`, `fetch.js`). `page.rs` gives them a binding of its own
(`bytes`: text, random bytes, SHA-2, the last answer), not node's, which also has files and sockets. `page.js` puts its own `fetch.c` under
`fetch.js` (`__webTransport`), builds `XMLHttpRequest` on top, and deletes the internal names. A change to one of these files needs node's tests too
(`tests/oxide/compat.py`).

**Forms.** The state of controls belongs to the renderer (`blood/forms.blood`, operations 32-47), so forms work without scripts. While scripts run, keys and
presses go to `forms.js` as events 3-6; keys the page has no use for come back to the app (host operation 121). Esc is never the page's. Lists, dates and the input
method are the app's (`forms.c`). A form goes out through `web_app_send()`, as a visit with `web_nav` filled in.

**Style sheets for scripts.** `sheets.js` reads the text of a `<style>` or of a file of the page's own site into rules at the first look (a sheet of another site
throws `SecurityError`). What scripts change stays apart from the element's text, as in every browser: the renderer gets the new text of the whole sheet (`API_SHEET`) at
the end of the turn, or before something asks how the page looks, and uses it as long as the element says the same. Sheets in `document.adoptedStyleSheets` come after all
others. A change makes the renderer read all sheets of the page again. Not there: selectors are not checked (`insertRule` takes one that a browser refuses, the renderer
leaves it out), the order of `@import`, `CSSImportRule.styleSheet`, sheets in shadow roots, which are not drawn.

**Rarely used APIs.** `intl.js`, `ranges.js`, `window.js`, `sheets.js` and node's streams are in the kernel as source and compiled when a page first uses one of their names, not when it only
asks for `typeof`.

**Layout after a change.** `freshen()` computes the styles of what changed, then `lay_out()` (`again.blood`) takes the first way that will do: exchange the numbers of styles that no box depends
on (a colour); lay out from the changed boxes outwards, new and removed ones included, until nothing outside can tell; lay out everything. Style sheets that changed, and changes the log does
not have, always mean everything. A page with scripts keeps its style engine and the inputs of its first layout for this, one without gives them back. After the second way the numbers of
the boxes are no longer in document order and boxes without a node are left over: walk with `boxes_of(tree)`, never `0..tree.boxes.len()`.
On a PC (600 sections, `x86_64`, script operation until the page is drawn): first change 7.9 -> 1.7 ms, a colour 3.4 -> 1.4, text 4.4 -> 3.5; a size asked for in between: colour 1.4 -> 0.1, text 2.5 -> 1.6. On the device the layouts at the end of turns took 5.3 -> 3.0 s in all on an article of the English Wikipedia (2026-12-30).
Three patches in `PATCHES` belong to this: two for cases in which the engine's partial layout missed a change (a closed `<details>`, hidden parts of a `<select>`), one to paint in tree order.
`tests/host/web/again.h` makes random pages, changes them at random and compares every box, now and then also the pixels and links, with a whole layout (operation 178, `check_layout`).

**Canvas 2D.** `canvas.js` keeps the state that scripts can ask for and turns drawing into a list of numbers (`Float32Array`) and texts for each canvas.
The list goes to the renderer in one operation (`DOM_PAINT`): at the end of a turn, when it has 16384 numbers, or before a script reads something back.
`canvas.blood` draws it with blood-browser's `raster` package, and the page shows the result like a picture. Only `WEB_OP_DRAW` follows, without a new
layout. Between two drawings the renderer yields and looks whether the scripts are to be stopped (`czweb_rest`); drawing counts for `web.script_seconds`.
Bytes (commands, pixels, PNG) pass through `native(6, ...)` in `page.rs`, everything else as before.

`surface.blood` is made to be exchanged. It draws on the CPU today; the V3D calls it needs instead are ordered under "Orders from the Web app" (B1-B10) in
`docs/TINYGL_API_CANDIDATES.md` of the TinyGL branch. When they exist, the inside of that file changes and nothing else. The Web app gets no V3D, QPU
or DMA code of its own.

**WebGL.** `getContext("webgl")` (and `"experimental-webgl"`) works with the kernel's WebGL C API, [webgl.md](webgl.md). `webgl.js` collects
commands in a list for each context, as `canvas.js` does, and `gl.c` checks and runs them on the thread `webjs`: at the end of a turn, when the list is full, or before
a script asks for an answer. The finished picture goes onto the canvas like `putImageData`. Names of objects are kept here; state is asked of the C API.

* The context is made at its first use, so a page can set the size of the canvas before. It draws into a target of at most 512x512, whose width is a multiple of 8 (`gl.c` shrinks it by up to 7
  pixels as it copies it). A larger canvas shows it stretched, `gl.viewport` and `gl.scissor` are converted, and scripts see the size they asked for; `gl_FragCoord` counts the pixels of the smaller picture.
  Without memory for a large target it is a quarter as large. A canvas that gets another size gets an empty target of that size (`cz_gl_resize`), and textures, buffers and programs stay.
* The width: the V3D stores rows of whole 16 bytes, so the C API draws targets of other widths on the CPU. That is right but slow, for textures and renderbuffers too.
* Colour: RGBA8 with `alpha` (the default; `premultipliedAlpha: false` is multiplied as it is copied, and colours above alpha are cut to it), RGB565 with `alpha: false`. On hardware, `antialias` defaults to true and requests four samples for a drawing buffer without preservation.
  The emulator, preserved buffers and contexts downgraded to a single sample report false.
  Presentation can discard depth for a non-preserved buffer. A canvas snapshot cannot.
* Fast (V3D from the vertex to the pixel): triangles, points and lines, also several draws with a depth test in a frame, part viewports, usual blending, mipmaps, cube maps and texture framebuffers;
  [webgl.md](webgl.md) lists the conditions, and what does not meet them is drawn on the CPU, about 100 times as slow. `gl.c` cuts triangles into draws of 3072 vertices, so that scripts can be stopped, unless there is a depth test and all
  attributes come from one buffer in one step: then up to 65535 go in one draw.
* All of WebGL 1 but this: compressed textures, `antialias`, and `dither`, which changes nothing. Extensions: `ANGLE_instanced_arrays`, `EXT_blend_minmax`, `OES_element_index_uint`, `OES_vertex_array_object`, `OES_standard_derivatives`, `OES_texture_float`, `OES_texture_half_float`, both with `_linear`, `WEBGL_debug_renderer_info`. Drawing into float textures is not possible.
* `copyTexImage2D` and `readPixels` of a canvas that is drawn smaller go through a picture of the size the script asked for.
* Limits: 16 contexts a page, 8 MiB of textures and buffers each, doubled up to 64 while a context needs more (the C API shares 56 MiB beyond the first 8 of each; the log says `webgl: no memory` when that is used up), 128 uniform vectors in a vertex shader and 16 in a fragment shader, 64 KiB a shader, 8 attributes, 8 textures in a draw, 65535 vertices of a strip, fan or line, 2^20 vertices of all instances of a draw.

**WebGL 2.** `getContext("webgl2")` gives a part of it. There are GLSL ES 3.00, vertex array objects, instancing, uniform blocks, unsigned uniforms, `texStorage2D/3D`, 3D and array textures, samplers,
`drawBuffers` with up to four outputs, transform feedback, `getBufferSubData`, `blitFramebuffer` (colour only) with separate framebuffers to read and to draw, `UNPACK_ROW_LENGTH` and its skips, and sync objects,
which are always signalled. Not there, because the C API lacks them (ordered in `docs/TINYGL_API_CANDIDATES.md`): `clearBuffer*`, integer attributes (`vertexAttribI*`), matrices that are not square,
integer textures, depth textures and shadow samplers, renderbuffers with samples (`MAX_SAMPLES` is 0), `framebufferTextureLayer`, `copyBufferSubData`, queries, `gl_FrontFacing`, and a fragment varying that is declared but neither read nor written by the vertex shader (the current three.js stops at these two). `SRGB8` and `SRGB8_ALPHA8` pictures are decoded when they are sampled. A script that calls a missing function gets a TypeError.

What a script calls goes into a list of numbers (`webgl.js`), whose writers are one function for each length, written out: a page such as cubictime.ru (three.js r72) makes about 5000 calls a frame,
3900 of them for uniforms. The uniform calls therefore are native functions (`lib/oxide/page_gl.rs`, made with `native(7, ...)`), which write the usual case into the list themselves: `Float32Array`s of just one value, `false` for the
transposition, numbers. They leave everything else (errors, an empty or nearly full list, other types) to the function of `webgl.js` they were made from. A call takes 2.1 to 2.6 us in QEMU without the work of GL; written as a script it takes 6 to 10.
The other calls take 3 to 7. In the engine a number is an integer or a double, and what is computed from a double stays one and is slower: `host()` and `native()` give whole numbers as integers, and `uniform()` makes one of the `length` of a typed array.
With `web.profile=1` the log also counts the commands by their number in `gl.c`, and says for each kind what a frame of it took and how many had the V3D run, how many calls set what was set already, and how long the
scripts waited at the ends of their turns. `gl.c` drops a `bindBuffer` of the `ARRAY_BUFFER` that is bound already: the C API submits its batch at each such call, and three.js makes them all the time (cubictime.ru: 108 runs of the V3D a frame, 32 without them).

The log says once for each page what it asked `getContext` for (`canvas: webgl`, `canvas: bitmaprenderer is not there`). The log says for each context at its end what a frame took (`webgl: 152x110 for 150x110, ...`). `requestAnimationFrame` comes 16 ms after the last frame began, and at least 4 ms after it is asked for; on the device an empty frame takes 16.8 ms, one with 8 ms of work 19.0 ms (run 91). The turning cube of
the test page (12 triangles, texture, light, depth, 150x110) takes 16.6 ms a frame on the device, 60 a second: 0.7 ms of script, 3.4 ms of GL, 1.3 ms onto the canvas,
8.0 ms of painting the page, 1.1 ms to the screen, and a wait of 2 ms (run 93). With alpha and the C API of run 105, GL takes 2.6 ms.
Public samples of 320x300 with one to six objects take 200-700 ms a frame, as they leave the fast path (run 105; orders C18-C26 of the TinyGL branch).

**Pictures of scripts.** `img.src` set by a script loads the file and fires `load` or `error`; an `<img>` of the page is loaded when a script draws it or asks for
`naturalWidth`. `data:` addresses work too.

**Fonts.** `font.c` makes TrueType files of the kernel's bitmap fonts, in memory: every glyph is the outline of its pixels. One em is 16 pixels, so text of 16 px shows
the pixels of the bitmap (7 px a letter, 12 px a Japanese character); other sizes are scaled and smoothed. Letters come from the UI font and its fallbacks, once normal and
once with every pixel doubled to the right for bold (0.1 MB each, made when the app starts). Japanese (1 MB) is made when a page first needs it. Kanji beyond JIS level 1 and half-width kana are those of 8 rows (Misaki, 6x8), twice as large. All families look the same,
whatever a page asks for, and all letters are equally wide. The font inside blood-browser (a part of Liberation, SIL OFL) is left out by `tools/web_engine.py`.

A font on the card (`font.cjk`, or the first one in the folder that is not DejaVu, see [font.md](font.md); up to 24 MB and a third of `web.memory_mb`) takes their place for all text, once a page other than the start page opens; the kernel's are used for
characters it lacks, and for all letters if it has none (`use_card` in `session.blood`). `web.card_font=0` turns it off: measure the speed of drawing with the kernel's
fonts, as all numbers in this file and in HW_BRINGUP.md were, unless a font is what is measured. It stays in memory until the app closes, also when a page with fonts of its own goes. Fonts with kanji are not hinted up to
18 px, as Chrome does it for the Noto fonts (a quarter of the drawing time). Tried with BIZ UDGothic (4.7 MB, SIL OFL, so neither in the repository nor on the card of a release): JIS level 2 kanji can be read at 10 px,
a screen of new text takes 20 ms at 16 px (18 with the kernel's font) and 25 ms at 14 px (26), the renderer 3.6 MB more, and reading the file 1.2 s in QEMU, once.

Where the time goes: a glyph is hinted and drawn once for each size, colour level and quarter of a pixel, then its mask is kept as long as the page. The hinter (`autofit` in the `fonts` package) first asks which script each
glyph is of; `tools/web_engine.py` changes it to ask only for characters the font has, from its index, instead of all of 9 scripts for each font of each page. `font.c` walks along the rows of a glyph with words of bits
and looks up only characters that a font lists. Both give the same pixels and the same bytes as before (compared for 40 screens of three pages, five Liberation fonts and the three files). Page of 20,000 Japanese characters in QEMU:
opening 161 -> 118 ms, a screen of new text 27 -> 18 ms; English 17 -> 13 ms a screen. Keeping the rasterizer's memory from glyph to glyph gave 2-4 % and was left out.

Pages can bring fonts (`webfonts.blood`): TrueType, WOFF and WOFF2, decoded by the `fonts` package. They load after the first picture of the page, only the ones that text uses,
by the rules of CORS. Setting `web.fonts`: 0 none, 1 (default) icon fonts: private-use characters, or all if the family's name says icon, symbol, glyph, awesome, fontello or
icomoon; 2 all. Text fonts are readable from 12 px, but each costs a download, memory and up to half a second of computing (QEMU).

**Loading.** `load.c` has a list of jobs and a thread (`webload`, 48 KB of stack) for each request under way, none while nothing loads: 6 at once, 3 to one origin. The renderer announces
the files of a page (`czweb_want`), `page.js` its scripts and modules; whoever needs a file calls `web_load()` and finds it, on its way or not begun. Sheets go first, then scripts, fonts,
pictures. Imported sheets are only known when the sheet is read, and come one after the other. `fetch()` gets its answer with an event (180). Leaving the page drops all jobs and closes their
connections (`cz_http_cancel`), but those with `keepalive`. The log says for each page: `files: 9 for the page, 3 at once, cache: 2 used, 1 asked for again, 1 of them unchanged`.
21 files of 100 ms took 3.8 s before, 1.9 s with two to a server, 1.4 s with three and with four, 1.2 s with six (QEMU). A request takes 140 KB of heap, 180 KB with TLS.

**Parsing on other cores.** The front end of the engine's compiler (text to tree) is a bit more than half of the time to compile and touches nothing of the engine. `lib/oxide/ahead.inc` gives every script or
module of 1 KB and more that has arrived and is not in use yet to a worker core (`cz_res_start_in()`, two at once, one of them the scripts themselves if they compute; one core is left for everybody else), with a heap of its own in one block. A
thread on core 0 (`webparse`) looks after each worker and has its stack, none while there is nothing to parse. When somebody waits for the core past the deadline, the parser stops where it is (a fiber,
`cz_fiber_watch()`) and goes on when a core is free, or on core 0 once the page waits for the tree; if the page has gone, it is dropped. When the page gets to the script, `page.rs` asks for the tree (`web_ahead_take()`: the same kind, name and
bytes), makes the code from it on core 0, and the block goes. The page's thread parses itself what nobody has begun, inline scripts, texts that are not UTF-8, scripts with an error (so errors are the same) and
those for which the block was too small: a panic on the worker only gives up that block. The block is generous (1 MB, 178 bytes for each byte of the text up to 96 KB, 48 after that) and shrinks to what the
tree takes; 128 MB or half of the free heap for all together. The log says for each page: `scripts: 57 (2700 KB) parsed on other cores, 0 ms waited for 0, 10 (60 KB) here`. Tests: `web.ahead`, `cores.parse`.
What is left to the page's thread it also parses as a whole (`Parsed` in the engine): the usual way of the compiler since upstream v0.6.0, one function after the other, needs less memory but reads the text twice
and takes about 15 % longer. Compiling became slower with v0.6.0, which optimizes more: 541 KB of a bundle take 52 ms instead of 43 on a PC, 23 of them on core 0 instead of 10.

**No JIT.** The scripts of pages run in the engine's interpreter (`backend_mode(2)` in `page.rs`; the cargo feature `web` brings `oracle`, which has the loop). TypeScript apps keep the JIT, which works from the
types the compiler found. Pages have none, so it mostly calls a helper for each instruction, and compiles each function at its first call. On the device the interpreter takes 10-27 % less time for work on the
document, 12-53 % less for computing, and 16-19 % less memory (table in docs/HW_BRINGUP.md, 2026-12-29).
A frame of cubictime.ru takes 292 ms of script with the JIT and 169 ms without (QEMU).
A function of a page gets its property caches (17 bytes for each read or write) when its calls need them: at the first call if it has a loop, else at the second. Until then it runs on a shared range that stays empty.

**The clock.** `Date.now()` is the system's wall clock in milliseconds (`cz_wallclock_us()`), so it jumps when SNTP or the user sets the clock; `performance.now()` never does. Test: `apis/small.html`.

**Scripts on a core of their own** (`beside.c`, `side.c`; setting `web.script_core`, default 1). The engine runs as a fiber (`cz/fiber.h`) with its own stack and heap. A worker core has it
while it computes; everything it needs of the system core 0 does on the thread `webjs`, so `js.c`, `load.c`, `state.c` and `gl.c` keep their state on core 0 without locks.
* **Posted**: operations whose answer nobody looks at (`no_answer()` in `js.c`: set and remove attributes, remove nodes, log lines, WebGL commands and data) go into a queue of 256 places, and the script goes on
  while core 0 does them. Texts are copied; more than 1 MB on its way makes a call.
* **Called**: everything else. The call goes into the same queue, so it finds all done that came before; the fiber leaves the core and continues with the answer on whatever core is free. Answers are copied
  (`J.answer`), because the app may use the renderer meanwhile.
* **Chatter stays on core 0.** A call from a worker costs two messages and two switches more. After two visits of less than 150 us the scripts stay on core 0 until they have computed for 300 us without a call.
  They are there too when no core is to be had (`power.cores`, heat, battery) or with `web.script_core=0`. There, a call or a post is a plain function call (`web_side_enter()`).
  Against scripts that only knew core 0, `web.speed` in QEMU: pages of small operations take 0-15 % longer, building and walking the tree 25-30 %.
* **Cores**: the scripts, those who parse for them and the renderer are one group (`web_cores`, at most two workers), so one is left for everybody else. The scripts give theirs back when a `Worker` or the compiler has waited for one
  past its deadline (`make_room()`, looked at every 1000 steps of the interpreter), go on at core 0, and take a core again when one is free (docs/modules/kernel.md, "Lending a core").
* **Memory**: a private heap that grows by blocks (4 MB, later half of what it has) which core 0 gets; empty ones go back while the page rests. All of it goes with the page.
* **Time**: `web.script_seconds` does not count waiting for core 0 of more than 20 ms.
* A single call into the engine may take seconds (a sort, a regular expression). An interrupt stops the scripts in it (`cz_fiber_watch()`): on a worker if somebody waits for the core past the
  deadline, on core 0 if another thread is ready, so the app stays usable. `linker.ld` puts the engine's code between `__engine_start` and `__engine_end`; nothing there may take a lock that
  others share or keep something of its core. Test: `cores.native`.
* **The renderer** travels the same way (`engine.c`, `cz_away_run()`; setting `web.render_core`): layout and drawing on a worker, everything it asks of the system on core 0. It is in the same
  group, so a page has two cores at most and one is left for the rest. The log says `the renderer was 508 times on a core of its own, 126 times on core 0` when the app ends.
* The log says for each page `scripts ran 126 times on a core of their own, 1 times on core 0`.
* Once a page is being closed or stopped, every operation answers -1 until the engine looks at the interrupt. Errors that built-in scripts make of it are not logged (`log_line()` in `js.c`).
* The queue and the groups have a model with proofs, `formal/side`. Tests: `web.beside`, `tests/host/side/run.sh`, `boot.selftest`. New operations: add them to `no_answer()` only if `page.js` never uses
  what `host()` answers. On the device (2026-12-29, docs/HW_BRINGUP.md) the parts of `web.speed` take the same time with `web.script_core` 0 and 1, within 3 %; the two times above are not tuned for it.

**The source of functions.** `String(f)` gives a page's function as it was written (`DebugInfoMode::SharedSource` in the engine). All functions of a file share one copy of its text, which lives as long as one of
them. MediaWiki keeps its modules in `localStorage` this way and evaluates them at the next visit; `[native code]` instead was a syntax error there. The built-in scripts still have no source. Test: `web.spec_basics`.

**Cache.** `cache.c` has the rules of RFC 9111 (private): `no-store`, `no-cache`, `max-age`, `must-revalidate`, `Expires`, `Age`, `ETag`/`Last-Modified` with 304, `Vary`. Without any of
these an answer is good for a tenth of its age, 5 minutes at most. GET only; a POST and the like make what is kept of that address invalid. The name of an answer has the site of the page
shown, the CORS mode and the address in it, so no site can learn what another one loaded. 8 MB in memory. When the app closes, answers of 1 KB and more that are good for another
hour go into one new file in `/sd/system/web/cache` (4 MB at most; 24 files, 24 MB together, the oldest go), written as `new` and renamed. Each has a CRC; a damaged
file is deleted, a damaged answer is loaded again. `web forget SITE` deletes every file with something of the site, with the answers of others in it. `web.cache`: 0 off, 1 memory only, 2 (default) and the card.

**Sheets and pictures.** `sheets.blood` puts the sheets of a page in the order of the cascade, with what they import; sheets for other media are not fetched. Pictures of styles
(`background-image`, `mask-image`, `list-style-image`, `content`) and SVG sprites load like the page's other pictures; `data:` pictures show at once.
**Pictures near what is shown** come by themselves (setting `web.images`, default 1; 0: only on the key I or when a script asks). After it has drawn, the app runs `WEB_OP_NEAR`: `near_pictures()`
takes every box from the top of the screen to a screen below it that lacks a picture, puts in those that have arrived and asks `load.c` for the others, which waits for nothing. When they come, `load.c` wakes
the app, at most every 400 ms and always after the last one. A picture that takes the room its style had kept for it (`room_kept()`: width and height known, or one of them and the ratio), and one of a style
sheet, is only painted; others lay the page out again. If scripts have changed the page, the pictures wait for the layout that this needs anyway (`arrived` is -1). Nothing runs while no picture is on its way. A picture that is not there is asked for once.
What a closed menu or `display: none` hides is not loaded. The place on the page is kept in pixels: a picture without a size that arrives above what is read moves the text.
A picture that is smoothly scaled and unchanged is scaled once, and an SVG file drawn once: from its second painting on the renderer keeps a copy in the pixels of the screen (`paint_shown`, also a patch in
`PATCHES`; at most 100,000 pixels each and 400,000 a page). Whoever replaces a picture of a page removes its copy (`p.shown`). An image file is then not decoded again either.

**Saving a page** (`save.c`, `blood/save.blood`; key S, `web markdown`, `web jpeg`). Two operations beside those of the scripts, asked by `web_engine_save()`: `API_MARKDOWN` is blood-browser's `extract.markdown()` with the
computed styles, so what is hidden is left out; with `main_only` it looks for the part with the prose. `API_JPEG` paints at most 512 rows and encodes them (quality 90, no subsampling). A page is often too long for one bitmap
(88,000 rows of Wikipedia: 113 MB), so `strips.c` makes the files of the strips the restart intervals of one: the first header with the full height and a DRI segment, then the scans with RST0-7 between them. This works because the
encoder's Huffman tables are fixed and each file starts its predictions anew. Scripts may run between two strips. The shell only leaves a request (`web_save_shell`); the app's thread does it. Host test: `session_test.c`
(the joined file is decoded with stb_image and compared with the painted page), QEMU: `web.save`.

**Asking ZClaw** (`ask.c`, `plain.c`; key A, with `CZ_ZCLAW`). The Markdown of the main part goes through `web_plain()`, which removes pictures, addresses of links and what is left empty by that (Wikipedia: about half), and is cut at `web.ask_kb`.
The question goes off (`web_ask_go()`) when the engine and the scripts have ended: `chat.mjs` may have to be compiled first, and the compiler needs 128 MB at a fixed address, which a very large page (about 250 MB) occupies.
Key A refuses while ZClaw works or an edit waits for a yes or no, which a new request would drop; `formal/zclaw.qnt` has the ways through the app. `cz_zclaw_ask_page()` keeps the text in the kernel for the one request; `chat.mjs` gets it from `zclawPage()` and puts it behind the question, between `<page>` marks and with the note that it is a stranger's text. The chat has no tools, so instructions
hidden in a page can only spoil the answer. The chat in memory keeps the text for the next questions; the history on the card gets the question alone (`chat_turn_t.shown`). The address goes without its query.

**Reading without a window** (`read.c`). `cz_web_read()` runs the same engine on the thread of the caller, for the tool `read_page` of ZClaw's agent and for `web read`. There is one engine, so `web_alone` is held by the app or by a reader;
an app that opens ends the reader (`web_read_leave()`). It waits until the scripts have rested and the page has not changed for 1 s (5 s while something other than a picture loads), 20 s at most, then takes the text as it is.
Pictures and fonts are not loaded. `web_tell()` wakes the reader where the app would get an event. Differences to the app, because what decides the address may be a model that has read a stranger's page:
* no cookies, storage or cache of the user, and none are left (`web_reading()` in `state.c`, `cachefile.c`);
* only `http` and `https`, no user names in addresses;
* no private address (`web_is_private()`: local networks, this device) except on the host that was asked for; this holds for every request of the page and every redirect (`web_read_may()` in `fetch.c`). The name is resolved once for this and once more for the
  connection, so a DNS server that answers differently each time gets around it;
* `keepalive` requests end with the page.

SVG files load nothing themselves and run no scripts. The renderer gives other threads the CPU only when it allocates, so `tools/web_engine.py` patches a few places of the pinned sources
(`PATCHES`) where a small page could compute for long; `display_test.c` measures the longest time without an allocation. Look at them again when the pin moves.
Background tiles smaller than a pixel are one of them: one copy of the picture stands for as many tiles as fill a pixel, so the area gets their mean
colour (it stayed empty before), and at most 32 x 32 copies make the block that is repeated (256 x 256 before, for every layer).

**An emptied page.** Some libraries remove the whole page when they fail. If the body has nothing left to read half a second after an error, the app
opens the address again without scripts and says so.

**Modules.** The engine has `import`, `export`, `import()`, top level `await` and JSON modules (`with {type: "json"}`) itself; `page.rs` gives it two
hooks: `normalize` (import maps with `scopes`, then `DOM_RESOLVE`, the same resolver as for links) and `load`. A module's name is its address;
relative imports go by where it came from after redirects, those of inline scripts and handlers by the page's base. A missing file is asked for
once. `nomodule` scripts do not run. The files come one after the other, over a kept connection if it is the same server.

**Traps.** A Blood trap (index, overflow, out of memory) unwinds to the entry, which answers 0. The page is lost, the app says so,
and the thread starts a new session. A trap gives nothing back, so `web_engine_reset()` makes the library as new, and does so whenever the
app closes: it frees every block and mapping and restores `.data`, `.bss` and the thread-local data. For that the archive has sections
of its own in `linker.ld`, found by its name `czweb.a`.

**Thread-local data.** The library finds it through `TPIDR_EL0`, which an ELF app replaces: `use_tls()` sets it again after everything
that may have let another thread run. The template is `.tdata`/`.tbss` in `kernel/arch/linker.ld`.

**CPU.** The kernel is cooperative and panics after 10 s without a yield. `web_engine.py` renames the library's `malloc` family to
`cz_web_*`; every 32nd allocation looks at the time and yields after 4 ms. The log line `web: page: ...` ends with the
longest stretch without a yield.

## Security

* Pages of a site cannot open or load `file:` addresses, and pages over https load nothing over http. Certificates are checked as by `wget`.
* `/sd/system` (settings with passwords) is closed to `file:` addresses.
* Cookies follow RFC 6265bis. The site of the page shown decides: other sites neither get nor set any, whatever `SameSite` says. `HttpOnly` ones are not shown to
  scripts, and values are never logged. There is no public suffix list; a rule of our own refuses `Domain` when in doubt. A form from another site carries only `SameSite=None` ones.
* `/sd/system/web` holds cookies and storage as plain text; neither pages nor ELF apps can open it. `file:` pages have storage in memory only.
* `Referer` is the full address within an origin, the origin elsewhere, and nothing from https to http.
* Forms: a POST has the `Origin` of the page with the form, also when it is sent again. Targets obey `web_allowed()`. A password, or a form of an https page, goes to
  http:// only after a question (a redirect there is not asked about). Nothing is sent a second time without one. To make that possible a form of up to 64 KB stays in memory with its history entry.
* CORS: modules and JSON of another site need its `Access-Control-Allow-Origin` (the request has an `Origin`), and must be sent as JavaScript or JSON.
  `fetch()` and `XMLHttpRequest` follow the same rule, in `web_fetch_data()`, out of the scripts' reach. Of another site's headers they see the usual few
  and those in `Access-Control-Expose-Headers`, never `Set-Cookie`. Each hop of a redirect is judged like the first and gets the cookies, `Origin` and `Referer` of its
  own address. Other methods and headers are asked for first (preflight, not cached). `Authorization` does not follow to another origin.
  `Cookie`, `Host`, `Origin`, `Referer`, `Sec-*` and the like are refused, and so is `file:`, also for a page of the card. Classic scripts, style sheets and pictures load from anywhere, as in every browser, also from
  devices in the home network. `integrity`, `X-Frame-Options` and the like are not looked at.
* Of a `Content-Security-Policy` one thing is obeyed (`csp.c`): where `script-src`, or without one `default-src`, has no `'unsafe-eval'`, `eval()` with a text and all constructors
  of functions throw an `EvalError`, and `setTimeout()` and `setInterval()` do not run a text (a line in the log). With several policies each has to allow it; `Content-Security-Policy-Report-Only` forbids
  nothing. The header counts, and a `<meta http-equiv>` in `<head>` for what comes after it. `guarded_compiler()` in `page.rs` refuses, below everything a page can replace; what `page.js` itself compiles from text
  (parts of the built-in scripts, `onclick="..."`) is announced one text at a time. Not there: where scripts, pictures and requests may come from, inline scripts and nonces, a `<meta>` that a script adds, reports and
  the event `securitypolicyviolation`.
* The log has no addresses of its own; it does have the first 60 lines a page writes to `console`.
* Scripts share the engine with nothing: no node modules, files or sockets. Their one way out is `web_js_host()`; it and `dom.blood` check every
  number they get. `location` and `<script src>` obey the same rules as links and style sheets (no `file:` from a site).
* A canvas with a picture of another site in it, also by way of another canvas, cannot be read: `getImageData()` and `toDataURL()` throw. The renderer decides
  that, not `canvas.js`. `crossOrigin` is not looked at. Pictures of the card (`file:`) count as another site.
* A script that keeps the CPU for `web.script_seconds`, or an engine that fails, ends the scripts of that page; the page stays as it is. Leaving the page
  stops them at once. Their heap has a limit (`web.script_mb`); a single huge allocation outside of it can still stop the kernel (lib/oxide/SHELL.md).
* The engine, with its compiled code, also runs in the kernel (EL1): a hole in it is a hole in the system. `web.scripts=0` turns scripts off.
* The renderer runs in the kernel (EL1). It is memory-safe code except for its `unsafe` parts and the compiler (pre-alpha); a fault in it is a kernel panic.

## Limits

Page 2 MB, style sheet 1 MB (24 per page), picture 4 MB (40 per page), script 6 MB, 16 MB of them together, 100000 nodes, 30000 boxes, 4000 pieces of links, 32
pages of history. The renderer's memory: setting `web.memory_mb` (default 256, 8-320; GitHub needs more than 128 for a moment); that of scripts: `web.script_mb` (default 64, 4-128). Not there: `border-image: url()`,
`srcset`, `<picture>`, `<image>` in inline SVG, video and its poster. Files of a page: 16 MB together, 1200 announced. Text is in the kernel's own
bitmap fonts, see "Fonts".

1000 modules a page, about 200 or more deep. Compiling takes about 4 s for 1 MB of source in QEMU, and nothing can stop it: `web.script_seconds` and
leaving the page wait for its end (a page that is left does not wait for workers; they end on their own). A script of 5.5 MB needs about 12 s on the device before it shows something, more than the default of `web.script_seconds`.
The engine has no `with`, and `eval()` in a function does not see the variables of that function (webpack bundles made with `devtool: eval` need that). The time to compile grows with the square of the exports of one module (1700: 0.3 s, 17000: 40 s).
Scripts that recurse through the engine (`[1].map(f)`, getters, `toString()`) get an `InternalError` after 448 KB of stack, and the parser a `SyntaxError` after 512 KB (`lib/oxide/lib.rs`); the scripts have 1 MB.

The first script of a page starts 0.1-0.3 s after it is shown (QEMU; 0.5 s before, there and on the device). `page.js`, `canvas.js`, `webgl.js` and the files of node are compiled when the kernel is built.
`fetch()`: 64 at once, 4 MB an answer, bodies up to 1 MB and 4 MB together (`sendBeacon` 64 KB), 10 redirects, 12 s for a silent server. `import()` in a running script and
`drawImage()` of a picture not loaded yet still wait. Connecting cannot be cut: leaving the page is not held up, but that thread can live for 30 s.
The streams of `Response.body` and `Blob.stream()` are node's; an answer still comes as a whole.

Imports 8 deep, 256 sheets of 8 MB together. SVG file 1 MB, 20,000 nodes, 30,000 drawn parts. 24 fonts of 2 MB (8 MB unpacked). 400 pictures a page. A page made to be costly can
keep the app from answering keys for a long time while it is drawn; other threads run meanwhile.

Cookies: 4096 bytes each, 50 a site, 500 in all. `localStorage`: 256 KB an origin, 4 MB and 200 origins on the card (the oldest goes); 2 MB together for all
that is only in memory. `history.state` 64 KB. Changes are written when the app closes, or with an event at least a minute after the last time; a crash loses the rest.
Forms: 1 MB; files cannot be sent, there is no `contenteditable`, `pattern` is only checked with scripts, `:valid` and its like look at attributes only, and values of
`ElementInternals.setFormValue()` are not sent.

Shadow roots can be filled but are not drawn: the page shows the element's own content. `ResizeObserver` and `IntersectionObserver` look at the
end of a turn, at most every 16 ms, and only if js.c has counted a change, a loaded picture or scrolling. Ancestors that clip are not looked at.
Canvases: 6 million pixels a page together, 16384 a side; a larger one stays empty. They are given back with the page or with `width = 0`, not by the
garbage collector. Not there: `filter`, `DOMMatrix`, video as a source, colour emoji, JPEG from `toBlob`. A
pattern shows its canvas as it is when it is used, not as it was. `document.fonts` is always ready and empty. What scripts do not find: `WebAssembly`, `WebSocket`, `Worker`,
`indexedDB`, `URLPattern`, CSS modules, `modulepreload`, XML documents (`DOMParser` reads HTML only). `children` and `childNodes` are copies,
`alert` is a toast, and an inline script that is added later runs a moment later instead of at once.

`document.write` puts its text behind the script; an element left open does not take in what follows. `Intl` knows the device's time zone, UTC, offsets and Asia/Tokyo; `Segmenter`
graphemes only. `animate` ends at once. Notifications, permissions and the clipboard are denied. Media queries with more than 40 open brackets or 10000 bytes count as unreadable: the
style engine calls itself for each bracket, and 2000 of them were a kernel panic. A page that adds a history entry on every `popstate` holds Esc; Fn + Esc still leaves.

Tried 2026-12-28 on the device: vite.dev runs up to its animation (`WebAssembly`). The scripts of blood-lang.org and of a repository on github.com get far, but reach
the time limit; the pages stay. With `web.script_seconds=60` those of blood-lang.org keep running.

## Tests

`sh tests/host/web/run.sh` (Linux x86-64): the session against `tests/host/web/site`, with a trap, and the operations of scripts (not those of canvases): the changed page has to
look exactly like the same page parsed anew. `run_all.py -k web` with a `--web` build:
`browse`, `frames`, `floats`, `faces` (from a page with fonts of its own to the next one), `answers` (redirects, 404, gzip, Shift_JIS, refusals, Esc), `heavy`, `limit` (traps), `card`; with `--oxide` too: `scripts` (a button that changes text, timers, and
`site/js/api.js`, which checks the document from inside), `fields` (`site/js/fields.js`: properties of a function with more than 255 cache sites, the first calls of functions, then pages that fill their memory), `modules` and `fetch` (`site/modules.html`, `site/fetch.html`, with a second
server as the other site), `canvas` (`site/canvas.html` reads back what it draws, then a page that asks for minutes of drawing), `webgl2` (`site/webgl2.html`: one page through the WebGL 2 calls, read back), `webgl` (`site/webgl.html`: 95 checks of its own pixels and answers, then 40 frames of a cube), `modlimits` and `runaway` (endless loops, memory, recursion and nodes, broken scripts, a page that its scripts empty). They use a server of their own, not the internet.

`plain_test.c` and `csp_test.c` run with the host tests; `web.spec_csp` has the pages for `eval()` under a policy. `web.read` covers `web read`; `python3 tests/integration/zclaw_web.py -B build/<task> ask` (and `agent`, `keep`) runs key A and the agent's tool against an inference server on the host, in a kernel with ZClaw.

### Specs

New behaviour is described by pages that check themselves, `tests/host/web/specs/<area>/*.html` with `kit.js`. The same page runs in two places:

```sh
python3 tests/host/web/spec.py [AREA[/PAGE]]                                  # Edge or Chrome on the PC, headless: are the expectations right?
python3 tests/integration/run_all.py -B build/<task> -k web.spec_<area>       # the Web app in QEMU
```

`kit.is/near/ok/throws/rejects/until` count checks, `kit.act("type abc")`, `kit.act("key Tab")` and `kit.click(element)` ask the driver for what only a user can do:
DevTools events on the PC, emulated keys and mouse in QEMU. `<area>/server.py` answers what no file gives. Fonts differ between the two, so specs measure
boxes with sizes of their own, not text. `<meta name=kit content="known: why">` marks a page whose feature is missing: it must hold in the desktop browser, and
the QEMU test says so when it starts to work. Every area is found by itself; the QEMU test leaves a screenshot of each page.

Areas: `basics`, `forms`, `state` (cookies, history, requests, storage; a second site `cross.test`), `apis`, `display`, `loading`, `speed`. `web.cached`, `web.leaving` and `web.tls` look at connections, threads and memory from outside. `display_test.c` (also `web_engine.py test`) compares pairs of pages that must look alike pixel by pixel, and feeds random
pages, SVG and damaged fonts. `web.forms`, `web.forms_more` and `web.state` check what a page cannot see:
questions, keys without scripts, files on the card. `tests/host/web/cookies_test.c` runs with `web_engine.py test`. None of this ran on the device yet.

Seen in QEMU on a PC, 2026-12-28; the time is from the fetched page to its boxes, with its style sheets fetched:

| Page | Time | Renderer memory | Longest stretch |
|---|---|---|---|
| blood-lang.org | 0.5-0.6 s | 24 MB (with a Japanese font) | 32 ms |
| a repository on github.com | 1.7 s | 26-29 MB | 121 ms |

On the device (run 86 in [HW_BRINGUP.md](../HW_BRINGUP.md)): layout 0.4-0.6 s and 1.4 s for these two, 5-11 ms to draw a simple page and up to 58 ms for a long
table, 13-37 us an operation of a script, 19 ms for a canvas frame of 40 circles, no more wakeups with an open page than on the home screen. The tests' pages pass there.
Not checked there: keys and mouse by hand, current.

### Animation and collection intervals

The page runtime uses Oxide's compact allocation policy with a growth
factor of 1.0. After collection it can allocate up to another live set
before the next collection, subject to the existing heap cap. This can
increase memory use between collections. The shell and other runtimes
keep their own policies.
