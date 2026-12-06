# The web page and the web host

Served folder: `web/` (only what is served lives there). `make web` puts `terep2.wasm` in it.

## Page modules (`web/`)

| File | What it does |
|---|---|
| `index.html` | the page: zip picker, map/car choices with previews, options (renderer tabs, quality, frameskip, draw distance, fix-ice, hide-banner, sound, minimap), the game area (`#screen` software canvas, `#gl` WebGL canvas, `#overlay` 2D text canvas, `#minimap`, `#prof` timing graph), pause menu, touch buttons. CSS is inline. |
| `terep2.js` | the page's logic: loads the module (`load()`), WASI imports, zip -> map choice -> `play()`/`loadGame()` -> `web_start`; the frame loop `frame()`; keys (`key()`, `SCANCODES` = PC scancodes the game expects); pause menu; prefs in `localStorage['terep2web']` (`savePrefs`/`loadPrefs`); canvas sizing by quality (`QUALITIES`, `sizeCanvases`); touch controls; minimap; audio. |
| `webgl.js` | `webglImports(canvas, getMemory, profiler)`: the module's `gl` imports, one per WebGL call, GL-style numeric names for objects (a `Map` number -> object), uniform locations as indices. Also `canvasContext`, `shaderSourceByName` and `profPhase`. |
| `shaders.js` | `shaders['name.vert' / 'name.frag']`: GLSL ES 3.00 texts; `#version` and `#define CASCADES n` are prepended by `webgl.js`. |
| `anniversary.js` | zip reading (own small reader, inflating with `DecompressionStream('deflate-raw')`), recognising the 30th Anniversary Edition / megapack / single-map zips; `NEEDED`/`WANTED` files, car and texture choices. |
| `preview.js` | map and car previews on the chooser (own small WebGL 2 code, relief-mapped map in 3D, turning car), PCX decoding through the module (`web_pcx*`). |
| `checkpoints.js` | (WebGL only, ~1500 lines) checkpoint files (parse/format), the race (laps, timing in physics ticks, HUD), the markers drawn into the GL context after `rzRender` with its depth buffer, the free camera (F6) and the checkpoint editor (pause menu). Talks to the module via `web_free_camera`, `web_editor_view`, `web_decals`, `web_smoke_rings` (the circles of the vapour at their foot: the module makes the puffs, renderer smoke sprites), `web_view`, `web_heightmap`, `web_car_*`. |
| `opl_player.js` | the AudioWorklet: runs `opl.wasm` (Nuked-OPL3, `host_web/opl_worklet.c`; its `WebAssembly.Module` comes in `processorOptions`) on the AdLib writes the page posts (`Uint32Array`: `reg << 8 \| value`, or `0x80000000` = reset), one render quantum at a time, allocating nothing. |
| `profiler.js` | the debug timing graph, only with `?prof` in the URL (loaded by a dynamic import; without it `profiler` is null and `profPhase` is a no-op). F8 hides/shows it. GPU timer queries + CPU per phase. |
| `car_editor/` | separate page (see architecture.md). |

## The module's exports (`host_web/web_main.cpp`)

Memory/files: `web_alloc`, `web_free`, `web_add_file(name, data, size)`, `web_clear_files`.
Game: `web_start(scale, fix_ice, hide_banner, gl, quality)`, `web_stop`, `web_advance(ms)` (returns
true when a frame was made), `web_step` (one physics tick, photo mode), `web_pause(on)`,
`web_key(scancode | 0x80 on release)`, `web_ticks`.
WebGL renderer: `web_canvas_size(w, h)`, `web_draw_distance(tiles)`, `web_free_camera(...)`,
`web_editor_view(on)`, `web_decals(ptr, n)`, `web_smoke_rings(ptr, n, spacing, rgb)`, `web_view()`, `web_text_count/x/y/size/rgb/str(i)`.
Software renderer: `web_picture`, `web_width`, `web_height`, `web_set_scale`.
Minimap / checkpoints: `web_minimap`, `web_heightmap`, `web_car_count`, `web_car_followed`,
`web_car_x/y/z/heading`, `web_car_wheel_count/x/y/z`.
Sound: `web_audio_start(on)`, `web_audio_writes`, `web_audio_count`, `web_audio_clear` (the queued
AdLib writes; `web_start` puts a reset first; `sendAudio()` in `terep2.js` posts them each frame).
Previews: `web_pcx(file, size)`, `web_pcx_width/height/pixels/palette`.

`host_web/web.hpp` is the contract between `web_main.cpp` and `gl_renderer.cpp`
(`gl_start`, `gl_frame`, `gl_tick`, `gl_resize`, `gl_set_draw_distance`, `gl_free_camera`, ...).

To add an export: `EXPORT("name") ret fn(args)` in `web_main.cpp`, call `wasm.name(...)` in JS.
Pointers are byte offsets into `wasm.memory.buffer`; re-create typed array views after any
call that may grow memory.

## Keys

The page maps `KeyboardEvent.code` to PC scancodes (`SCANCODES` in `terep2.js`) and passes them
to the game. Handled by the page itself before that: Esc (pause menu), F8 (timing graph, only with `?prof`, WebGL
only), Space in photo mode (one tick), and whatever `checkpointsKey` takes (free camera/editor).
Keys the GL host handles itself are in `game_keys()` (`gl_renderer.cpp`): Tab, F1–F5 cameras,
`[`/`]` gravity; the chase camera's keypad distance in `updateCamDists`; F6 (free camera) in
`checkpoints.js`. The rest goes to the game (`game_key`).
Free (unused by the game) keys if you need one: F7, F8 (now the graph), F11/F12 are the browser's.

## Options and prefs

Options live in `index.html` and are mirrored in the pause menu (`pause*` ids) where they make
sense; `savePrefs`/`loadPrefs` persist them. Pattern for a new boolean option: checkbox in
the options (class `gl-only` if WebGL only) + the pause menu copy, synced when the menu opens
(`setPaused`), `onchange` handler that applies and calls `savePrefs()`, a field in both pref
functions.

## Quality presets

`QUALITIES` in `terep2.js` (canvas resolution) + `gl_start` in `gl_renderer.cpp` (shadow map
size, cascades, reach): high = 3 cascades of 2048 at full resolution; medium = 1 of 2048 up to 25
tiles at 0.75 resolution; low = 1 of 512 up to 20 tiles at 0.5.
