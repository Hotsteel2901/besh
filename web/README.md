# Besh on Pages

Use Node 24. Run `npm ci && npm run typecheck && npm run build` here.
The Next static export in `out/` mounts at `/besh/`, including on a local server.

The checked-in WebAssembly reactor is built from the native lexer and allocator.
With the official wasi-sdk 35 release unpacked, run
`WASI_SDK_PATH=/path/to/wasi-sdk sh wasm/build.sh`.
Review and commit the rebuilt binary with lexer changes. No host WASI descriptors
are provided. The module has a 4 MiB memory ceiling. The TypeScript command
interpreter handles a bounded virtual session with no eval, subprocess, cookie
or disk API. The playground supports word tokens, simple variable assignment,
echo, cd, ls, mkdir, cat, upper, sort, wc, abbr, help, pipes and output redirects.
It has no native POSIX process semantics. Browser history lives in React state.

From repository root, serve a parent containing a besh symlink to web/out.
Use `python3 tests/browser.py http://127.0.0.1:8071/besh/` with Playwright
and Chromium. Set CHROMIUM to use an installed browser and SHOTS to keep images.
