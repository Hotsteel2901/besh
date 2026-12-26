# Changes since 0d1562f

* Share bounded arithmetic evaluation between expansions, commands and C-style loops.
  Fix assignment splitting, temporary environment restoration, continued pipelines
  and callback handling. Tab supports array replies and developer word fallback.
* Keep multiline functions intact, restore long UTF-8 history entries and diagnose a bare `[`.
* Added shell option presets, XDG fallback, here strings, ANSI-C escapes,
  capture and pipeline arrays, mapfile/readarray, eval, builtin, hash, shopt, printf, command, lastpipe
  and synthetic traps. See [limits](COMPATIBILITY.md).
* Fixed status handling in lists and substitutions, background PID ownership,
  recursive glob result allocation, array growth and redirection buffering.
  Bounded brace products and replaced linear integer exponentiation.
* Added editor hooks, developer command completions, character and word
  suggestion acceptance, bracketed paste, improved cluster deletion and
  locked history appends. Startup defaults changed for noninteractive scripts.
* Rebuilt the bilingual static site with a Wasm lexer, virtual session,
  browser checks and measured performance tables.
