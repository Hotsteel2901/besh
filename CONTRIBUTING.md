# Developing Besh

Start with a minimized script and a reference version. Include stdout, stderr,
status and expected filesystem effects. Keep fixtures in temporary directories.
Avoid running untrusted shell input on a workstation. Run the legacy harness on
an isolated runner because some original cases use fixed /tmp paths.

## Ownership and execution

* memory.c owns the checked allocation helpers shared by native and Wasm builds.
  lexer.h describes the portable lexer. The caller owns its input. The lexer
  owns token_text up to the next token or lexer_free.
* parser.c builds and frees AST nodes. The evaluator borrows words and owns
  the expanded vector. Function bodies live in the shell registry.
* arithmetic.c evaluates scalar expressions for expansions, commands and loops.
* expand.c implements substitutions, field creation, brace products
  and path traversal. Specific child PIDs belong to their waiters.
* executor.c handles lists, condition context, pipelines, jobs and descriptor
  restoration. Small documents use a pipe and larger documents a temporary file.
* runtime.c owns synthetic trap dispatch, command hashing, mapfile, eval and
  initial completion rules. format.c validates native printf conversions. builtins.c registers names and parses options.
* main.c holds the session, variables, signals, editor, history, prompt and
  startup. unicode.c maps byte offsets to common editing clusters and columns.
  Signal handlers must leave allocation, parsing and job updates to safe points.

## Checks

Host CI restores the default SIGPIPE disposition for both shells before legacy comparisons. Ignored SIGPIPE can interleave diagnostics from concurrent pipeline writers with reader output.

Build with make clean and make CC=clang CFLAGS='-O2 -Wall -Wextra -Werror'.
Run make test, make test-compat and make test-asan. Install Bash, Dash, Zsh,
Fish, Python 3, Git and a C compiler. Run make fuzz-lexer CC=clang and
./fuzz-lexer -runs=30000 /tmp/besh-seeds with a fresh copy of tests/cases.
Never use the original directory as the fuzzer's writable corpus.
See [benchmarks](PERFORMANCE.md) and [web checks](web/README.md).
