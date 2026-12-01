# docs/: maps of the code

Short maps for finding your way without reading everything. The top-level `README.md` is the
long description of the game port (fixed point types, global state, verification, bugs of the
original); these files are about **where things are** and **how the pieces talk**.

| File | Read it when the task is about |
|---|---|
| [architecture.md](architecture.md) | anything: the layers, which file owns what, the frame's flow |
| [web.md](web.md) | the page (`web/*.js`), the wasm exports/imports, the frame loop, options, keys, checkpoints |
| [gl-renderer.md](gl-renderer.md) | the WebGL renderer (`host_web/rz`, `gl_renderer.cpp`, `shaders.js`): passes, shadows, terrain, objects, performance |
| [build-and-test.md](build-and-test.md) | building (native, wasm), the replay tests, testing the page in a headless browser, toolchain gotchas |

Rules of the repository worth knowing before editing:

- Comments and docs are in English, in the existing plain style ("the X: what it is"), long
  explanatory comments at the top of each file. Keep that style.
- `src/` must stay byte-for-byte identical to the original at render scale 1: `make test` after
  touching it. The web renderer (`host_web/`, `web/`) has no such constraint.
- `web/terep2.wasm` and `data/` are not in git (build output, and the maps belong to their author).
- Commits: author `harrison3000 <harrison3000@users.noreply.github.com>`.
