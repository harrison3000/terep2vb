# terep2c: index

Terep2 (1996 DOS racing/soft-body game) rewritten in C++ from its disassembly, played mainly in a
web page (WebAssembly + a WebGL 2 renderer). Start here, then open only the doc you need:

| Doc | For |
|---|---|
| [docs/architecture.md](docs/architecture.md) | layers, which file owns what, one frame end to end |
| [docs/web.md](docs/web.md) | page modules (`web/*.js`), wasm exports, frame loop, keys, options/prefs, quality |
| [docs/gl-renderer.md](docs/gl-renderer.md) | WebGL renderer (`host_web/rz`, `gl_renderer.cpp`, `shaders.js`), passes, shadows, profiling (F8) |
| [docs/build-and-test.md](docs/build-and-test.md) | make targets, toolchain gotchas (`#embed` needs clang 19+, WASI sysroot), replay tests, headless browser testing |
| [README.md](README.md) | the long description of the game port: types, global state, verification, bugs of the original |
| [TODO.md](TODO.md), [PLAN.md](PLAN.md) | open items; the original plan (historical) |

Quick map:

```
src/        the game (no dependencies); must stay identical to the original: make test
host/       SDL2 host (terep2vb) + shared host code; Nuked-OPL3 submodule
host_test/  headless replay host (terep2-headless)
host_web/   web host: web_main.cpp (exports), gl_renderer.cpp (game -> renderer), rz/ (renderer)
web/        the served page: terep2.js, webgl.js, shaders.js, checkpoints.js, profiler.js, ...
tests/      Win16 recordings; tools/  helpers; docs/  these maps
```

Rules: comments and docs in English, in the existing style; `data/` (maps) and
`web/terep2.wasm`, `web/opl.wasm` are not in git; commit author `harrison3000 <harrison3000@users.noreply.github.com>`.
