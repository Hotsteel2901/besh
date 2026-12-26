# Besh

[Playground and manual](https://hotsteel2901.github.io/besh/) · [中文](README.md) · [Compatibility](COMPATIBILITY.md) · [Measurements](PERFORMANCE.md)

Besh is an independent C shell with a Bash-style language subset, directory stacks, history suggestions and programmable completion. Try it in a separate terminal. Verify scripts before relying on it in production.

## Build and run on Linux

Install Git, GNU Make, GCC or Clang and libc headers.

~~~sh
git clone https://github.com/Hotsteel2901/besh.git
cd besh
make -j2
./besh -c 'echo {05..1..2}'
./besh -c 'for ((i=0; i<3; i++)); do echo "$i"; done'
./besh
~~~

Use Ctrl-D to leave. Pass a script path followed by arguments to run a file. To install locally without overwriting an existing binary, run the following from the build directory.

~~~sh
mkdir -p "$HOME/.local/bin"
test ! -e "$HOME/.local/bin/besh" && install -m755 besh "$HOME/.local/bin/besh"
~~~

Keep the previous binary and configuration. In a clean checkout use git pull --ff-only and make clean && make && make test before manually replacing your binary. Remove only the binary you installed to uninstall. The build leaves your login shell and configuration alone.

## Configuration

Interactive startup reads $XDG_CONFIG_HOME/besh/config (default ~/.config/besh/config) or falls back to ~/.beshrc. Check for both before upgrading. Scripts and -c skip these files. New history entries append to ~/.besh_history on normal exit. Avoid typing secrets. Use a temporary empty HOME and XDG_CONFIG_HOME to diagnose configuration errors.

~~~sh
PROMPT="%~ %# "
setopt autosuggest syntaxhighlight
abbr -a gs "git status"
complete -W "build test clean" task
preexec() { echo "run $1"; }
~~~

Right arrow accepts a suggestion, Ctrl-F accepts one cluster and Alt-F accepts a word. Tab accepts or completes. Ctrl-R searches history. Bracketed paste folds newlines into spaces before submission.

## Migration

Put --mode=modern, --mode=bash, --mode=posix, --mode=zsh or --mode=fish before -c or a file. Inspect BESH_MODE. Modern scripts disable implicit cd and recursive globbing by default. Use setopt autocd globstar to restore those older defaults. For Bash compare output, exit codes and files first. Port Zsh hooks as functions. Rewrite Fish assignments and function syntax. No automatic config conversion is attempted.

Run help for the builtin index and hash -r to reset cached executable paths. See [development](CONTRIBUTING.md), [changes](CHANGELOG.md), [security](SECURITY.md) and [license](LICENSE).
