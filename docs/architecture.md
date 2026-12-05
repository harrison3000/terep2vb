# Architecture

## Layers

```
                 +-----------------------------------------------+
 the game        | src/        (no OS, no libraries)              |
 (C++17, GNU)    |  physics, cameras, software rasteriser, sound  |
                 |  registers, loading of the map's files          |
                 +-----------------------------------------------+
                      ^ game_init / physics_tick / game_frame / game_key
        +-------------+--------------+----------------------------+
        |                            |                            |
 host/ (SDL2, native)        host_test/ (headless)        host_web/ (wasm32-wasip1)
  sdl_main.cpp window,        main.cpp replays the         web_main.cpp: exports for the page
  keys, timers;               Win16 recordings, compares   gl_renderer.cpp: game -> renderer
  opl_sound.cpp OPL3 -> SDL   frames (make test)           rz/: the WebGL 2 renderer
                                                                 ^ imports "gl" (rz_gl.h)
                                                           web/ (the page, served as is)
                                                            terep2.js, webgl.js, shaders.js ...
```

`common/pcx.cpp` (PCX reader) is shared by the game and the web renderer. `host/common.cpp`
(starting/freeing a game, case-insensitive file opening) is shared by all hosts.

## The game (`src/`)

Described at length in the top-level README ("Layout", "C++ style", "Global state", "Cars").
Quick index:

| File | Owns |
|---|---|
| `terep.hpp` | every type (`Vec3`, `Coord`, `Pos`, `Car`, `CarVertex`, `CarSpring`, `Particle`...) and prototype; the state structs `world`, `camera`, `render`, `map_tables`, `contact` |
| `fixed.hpp` | `Angle` (0x10000 = 360°), `Q15` |
| `state.cpp` | the global state and `state_reset()` |
| `physics.cpp` | the soft body: `Car::` methods, wheels, springs, collision, particles (ice, smoke) |
| `game.cpp` | one frame (`game_frame`: views, text), keys (`game_key`), `extra_options` |
| `load.cpp` / `car_file.cpp` | the map's PCX layers, fog/translucency tables, `carN.dat` parsing, `game_init` |
| `scene.cpp` / `raster.cpp` / `car_draw.cpp` | the software renderer (terrain, sprites, polygons, the car's bytecode model) |
| `camera.cpp`, `terrain.cpp`, `math.cpp`, `text.cpp`, `sound.cpp` | what the names say |

Timing everywhere: physics at 120 Hz (`physics_tick`), picture at 60 Hz.

Units: positions are unsigned 8.24 in cells ("tiles"); the map is 256 x 256 tiles; heights are
bytes (0..255), `16/256` tile per unit in the GL renderer. The GL side converts with
`value / 16777216.0f` (`F_8_24`, `tiles()` in `gl_renderer.cpp`).

## The web build (`host_web/` + `web/`)

Two wasm modules: `web/terep2.wasm`, the game + `web_main.cpp` + `gl_renderer.cpp` + `rz/`; and
`web/opl.wasm`, Nuked-OPL3 alone (`host_web/opl_worklet.c`, freestanding, no imports), run inside
the AudioWorklet (`opl_player.js`). The game's AdLib writes are queued in `terep2.wasm` and the page
posts them to the worklet once a frame (a transferred `Uint32Array`); they are heard from the next
render quantum on. No Emscripten: clang for `wasm32-wasip1`, a "reactor" (no `main`); the page calls
its `web_*` exports. Imports: `wasi_snapshot_preview1` (a tiny subset, in `terep2.js`) and
`gl` (WebGL, in `webgl.js`).

Two renderers on the page:

- **software**: `game_frame()` draws the original picture into the 8-bit screen,
  `web_advance` converts it to RGBA (`web_picture`), the page puts it on a 2D canvas.
- **WebGL** (the main one): `game_frame` is *not* called; `gl_renderer.cpp` (`gl_frame`) does
  what it did besides drawing (engine sound, keys Tab/Q/[/]/F9, texts) and feeds the renderer
  (`rz*` calls: car vertices, sprites, camera), and `rzRender` draws with WebGL. Texts are
  returned to the page (`web_text_*`) and drawn on a 2D canvas over the GL one.

## One WebGL frame, end to end

```
requestAnimationFrame -> terep2.js frame(now)
  checkpointsBeforeFrame()                         checkpoints.js: free camera / editor input
  wasm.web_advance(ms)                             web_main.cpp
    physics_tick() x N (120 Hz) + gl_tick()        game physics; gl_tick filters the internal camera
    if a 60 Hz frame is due: gl_frame(frames)      gl_renderer.cpp
      game_keys, engine_sound, updateCars (rzSetObjectVertices...), updateSprites, fog, FOV
      rzRender -> renderFrame                       rz/rz_render.cpp (see gl-renderer.md)
      draw_texts -> web_text()
  checkpointsAfterFrame()                          draws checkpoint markers with the same GL context
  drawTexts(), checkpointsOverlay(), drawMinimap() 2D canvases over the GL canvas
  sendAudio()                                      AdLib writes -> audio worklet (opl_player.js + opl.wasm)
```

The debug timing graph (`?prof` in the URL, F8 toggles; `web/profiler.js`) measures exactly these phases; see
`gl-renderer.md#profiling`.

## Other folders

| Path | What |
|---|---|
| `tests/` | `run_tests.sh` + one directory per Win16 recording (`record.txt`, frames) |
| `tools/` | `wasi_run.mjs` (runs the wasm test host with node), synthetic car makers (`synth_model.py`, `face_car.py`) |
| `web/car_editor/` | standalone car editor page (text <-> carN.dat, 3D editing); independent of the game module |
| `web/checkpoints/` | checkpoint files of some maps, `list.txt` lists them |
| `docs/` | these maps; `high_resolution.gif` |
| `PLAN.md` | the original decompilation plan (historical) |
| `TODO.md` | what is still open |
