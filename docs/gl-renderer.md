# The WebGL renderer (`host_web/rz`, `host_web/gl_renderer.cpp`, `web/shaders.js`)

A web-only copy of renderizeitor (github.com/harrison3000/renderizeitor), compiled into
`terep2.wasm` (`-std=c++23 -fno-exceptions -fno-rtti`, its own flags in the Makefile).

## Two sides

- **`gl_renderer.cpp`** (game side, gnu++17, "gambiarras" welcome): creates the context
  (`gl_start`: quality, map layers, cars), and every frame (`gl_frame`) moves the game's state
  into the renderer: `updateCars` (car vertices -> `rzSetObjectVertices`, wheels),
  `updateSprites` (particles -> `rzSetSprites`), `updatePuffs` (checkpoint vapour -> `rzSetMarkerSprites`), camera mode and filters (`CamFilter`, FOV by
  speed), fog. `loadCar` turns a `Car`'s model into renderer objects (polygons, textured,
  glass, wheels). Keys of the GL mode in `game_keys`.
- **`rz/`** (the renderer): public C API in `renderizeitor.h` (`rzCreate`, `rzRender`,
  `rzSet*`, objects, sprites, decals...), implemented in `rz_api.cpp` and the files below.
  `rz_internal.h` has `RzContext`, the internal structs (`Object`, programs, uniforms) and
  all the tuning constants (`k...`). `rz_gl.h` declares every WebGL function used.

## Files of `rz/`

| File | Owns |
|---|---|
| `rz_api.cpp` | the C API entry points, errors (`rzGetError`), size, fog, camera mode setters |
| `rz_render.cpp` | program creation (all shaders compiled at once, `startPrograms`/`linkProgram`), `createRenderer`, **`renderFrame`** (the frame's passes) |
| `rz_camera.cpp` | the cameras (chase with "bubble" against terrain, frozen, internal, overview, free, retarget flights), `updateCamera` -> view-projection |
| `rz_terrain.cpp` | the terrain mesh (256x256 grid, chunks of 16x16 quads with bounds for culling), tile atlas mip levels, shadow-depth meshes with LOD (merged flat quads, 3 levels), `drawTerrain`, `updateTerrain` (ice breaking) |
| `rz_border.cpp` | the world past the map: "skirt" (generated terrain continuation with noise, bands of coarser LOD) and the boundary wall |
| `rz_shadow.cpp` | cascaded shadow maps: cascades 0/1 (terrain + objects every frame), 2 (terrain only, redone when the eye moves far); "overview" mode = one map of the whole terrain; texel snapping |
| `rz_object.cpp` | objects (cars): convex polygons fanned into triangles, VBOs, `prepareObjects` (upload of moved vertices, culling by fog and frustum), `drawObjects`, `drawObjectsDepth`, decals |
| `rz_wheels.cpp` | wheels: tyre mesh per wheel built once, a matrix per frame, own program (`wheel.vert/frag`); textured faces with the objects' program |
| `rz_glass.cpp` | translucent grey polygons: multiplicative filter + specular, one pass, no sorting |
| `rz_sprites.cpp` | smoke/debris quads (instanced), their array texture (debris spray + smoke loop) |
| `rz_sky.cpp` | full-screen triangle at max depth: sun/moon, clouds |
| `rz_texture.cpp` | object textures from 8-bit PCX (square power of 2), fallback texture |
| `rz_math.cpp` | `Mat4`, frustum tests |

## The frame (`renderFrame`, in order)

| Phase (profiler name) | Work |
|---|---|
| prepare | `updateCamera`, `prepareObjects` (vertex uploads, culling) |
| shadows | `renderShadowMaps`: depth passes into the cascade layers (terrain LOD meshes + objects + wheels) |
| terrain | clear, per-frame uniforms of the opaque programs, `drawTerrain` (visible chunks, up to the fog's end; opaque blocks without discard, then blocks with transparent texels with the `TERRAIN_HOLES` variant, see `RzContext::blockClass`), `drawSkirt` |
| cars | `drawObjects`, `drawWheels`, `drawWheelFaces` |
| effects | `drawSky`, `drawGlass`, `drawTexturedGlass`, `drawSprites`, `drawWall` |

Then, on the page: `checkpointsAfterFrame` draws markers in the same context. The vapour at the
checkpoints' foot is not drawn there: the page sends only their circles, when they change
(`web_smoke_rings`); `gl_renderer.cpp` (`gl_smoke_rings`, `updatePuffs`) works out the puffs each
frame before `rzRender` and gives them to the library with `rzSetMarkerSprites` (a second sprite
list, one colour for all of them), and `drawSprites` sorts and draws them with the game's sprites.

## Shaders (`web/shaders.js`)

Pairs used: terrain, wheel (the tyres), object, depth, object_depth (+depth.frag), wall, glass, sprite, sky.
The terrain's and the tyres' share their shadow and fog code as JS snippets (`shadowVertGLSL`,
`shadowFragGLSL`, `fogGLSL`). The sprites have a single path: debris and smoke are layers of
one array texture (the smoke's: a loop of pictures, `buildSmokeFrames` in `rz_texture.cpp`),
coloured per instance. The terrain is always textured: without the map's atlas it
binds `fallbackAtlasTex` (one chequered layer).
`CASCADES` define: 3 (high) or 1 (medium/low). Lighting is simple: full light up to 45° from
the light, then darker down to a shade level; fog by distance from a fog origin; PCF shadow
lookups in a `sampler2DArrayShadow`.

## Adding a WebGL call

1. Declare it in `rz_gl.h` with `RZ_GL(name)` (OpenGL ES 3.0 name and signature; add any
   `GL_*` constant there too).
2. Implement it in the object returned by `webglImports` (`web/webgl.js`): convert numbers to
   objects with `obj(n)`, pointers to typed views with `u8()/i32()/f32()`.
3. Never call `glGetError` or anything that reads back in the frame: in WebGL it waits for the
   GPU.

## Profiling

Opening the page with `?prof` (e.g. `index.html?prof`) shows (F8 hides/shows it) `web/profiler.js`'s graph: GPU time per phase via
`EXT_disjoint_timer_query_webgl2` and CPU time via `performance.now()`, averaged over 60
frames, history of 240. Phases are marked from C++ with `profPhase("name")` (import
`gl.profPhase`, declared in `rz_gl.h` and `web.hpp`); a mark ends the previous phase. The phase
names and colours are the `PHASES` list in `profiler.js` (unknown names are ignored, so add new
ones there). Page-level phases: `physics` and `game` (web_main/gl_renderer), `page` (JS after
`web_advance`). Notes: CPU time of draw phases is only command submission (Chrome runs WebGL
asynchronously); Firefox exposes the timer extension only with a pref; without it only CPU is
shown.

## Performance knobs

- Draw distance (fog end = 1.5x start) limits terrain chunks, objects and shadow reach.
- Shadow quality: `gl_start` table; cascade sizes/splits in `rz_internal.h` / `rz_shadow.cpp`.
- Terrain shadow LOD: `kDepthTolerance`, `kDepthRefreshFrames` (`rz_internal.h`).
- Skirt bands `kSkirtBands`, sprite limits `kMaxSprites`, `kMaxMarkerSprites`.
