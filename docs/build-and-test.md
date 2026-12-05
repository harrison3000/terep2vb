# Building and testing

## Targets (Makefile)

| Command | Result |
|---|---|
| `make` | `terep2-headless` (test host, no dependencies) |
| `make sdl` | `terep2vb` (SDL2 + Nuked-OPL3; `git submodule update --init` first) |
| `make test` | replays `tests/*/record.txt` against `data/<map>`, compares frames |
| `make web` | `web/terep2.wasm` and `web/opl.wasm`; serve with `python3 -m http.server -d web` |
| `make wasm-test` | test host built for wasm32-wasip1, replays run with node (`tools/wasi_run.mjs`) |
| `make coverage` | clang source coverage of `src/` over the tests, `build/cov/html` |

Objects go to `build/` (one per source, header dependencies in `.d` files), so `make -j8` works.

## Toolchain requirements

- `src/text.cpp` uses `#embed "font.pbm"`: needs **clang 19+** or g++ 15+. clang 18 fails
  with "invalid preprocessing directive".
- `make web` / `make wasm-test`: clang + wasm-ld + a WASI sysroot with libc++
  (`WASI_SYSROOT`, default `/usr/share/wasi-sysroot`, e.g. the wasi-sdk's).
- Ubuntu's packages (`wasi-libc`, `libc++-NN-dev-wasm32`) put headers in
  `/usr/include/wasm32-wasi` and libs in `/usr/lib/wasm32-wasi`, not a sysroot; a fake sysroot
  of symlinks works (`/tmp/sr/include/wasm32-wasip1 -> /usr/include/wasm32-wasi`, same for
  `lib/`), but their libc++ is built with exceptions, so linking with `-fno-exceptions` leaves
  `__cxa_allocate_exception`/`__cxa_throw` undefined (stub them for a test build only).
- Maps are not in git: `data/Asphalt` etc. must exist locally for `make test` and for testing the
  page (the page takes a zip of a map folder).

## The replay tests

`tests/run_tests.sh [binary]`: every recording at 1x (FNV hashes recorded by the Win16 port),
plus each scale that has a `hashes_Nx.txt`. `terep2-headless -R recdir mapdir` writes, `-C`
only compares, `-s N` scale. Anything in `src/` must keep these passing. The web renderer is
not covered by them.

## Testing the page in a headless browser

Works with Playwright + Chrome using SwiftShader (no GPU):

```js
const b = await chromium.launch({ executablePath: '/usr/bin/google-chrome',
    args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'] });
const p = await b.newPage({ viewport: { width: 1024, height: 640 } });
p.on('console', (m) => console.log(m.text())); p.on('pageerror', (e) => console.log(e.message));
await p.goto('http://localhost:8000/index.html');           // python3 -m http.server -d web
await p.setInputFiles('#zip', 'asphalt.zip');               // zip of data/Asphalt
await p.waitForTimeout(1500);
await p.click('#playZip');                                  // WebGL tab is the default
await p.waitForTimeout(5000);
await p.screenshot({ path: 'shot.png' });
```

SwiftShader runs at ~10 fps and has no `EXT_disjoint_timer_query_webgl2`; to exercise the
profiler's GPU path, fake the extension in an init script (patch `getExtension`,
`beginQuery`/`endQuery`/`getQueryParameter` for `TIME_ELAPSED_EXT` = 0x88BF and
`GPU_DISJOINT_EXT` = 0x8FBB). Real GPU numbers need a real browser.
