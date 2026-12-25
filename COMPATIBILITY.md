# Compatibility · 兼容性

A pass applies to a named example. No preset supplies another shell's entire grammar.
All presets use Besh's own evaluator. Reference shells are subprocesses of the tests only.

| Example | Bash | Zsh | Fish | Besh |
|---|---|---|---|---|
| echo hello through cat | yes | yes | yes | common pipeline |
| {5..1} | yes | yes | different range syntax | tested, disabled by POSIX preset |
| **/*.c includes current directory | globstar | default | recursive wildcard | shopt -s globstar or zsh preset |
| capture groups | BASH_REMATCH | MATCH / match | string match | POSIX ERE subset |
| pipeline results | PIPESTATUS | pipestatus | pipestatus | PIPESTATUS, pipefail |
| event handlers | trap | TRAP functions | event functions | EXIT, ERR, DEBUG and function RETURN subset |
| editor | Readline | ZLE | built-in | history, suggestions, lexer colors, programmable Tab |
| structured data | indexed and associative | indexed and associative | lists | indexed arrays only |
| implicit cd | interactive option | interactive option | interactive | interactive modern, zsh and fish presets |
| custom completion | complete | compsys | complete | -A, -W, -F, -o nospace/default subset |

The Bash differential cases cover selected IFS, quoted arrays, heredoc order,
regex captures, status propagation, redirects, temporary Git and C build fixtures.
Zsh comparisons cover descending ranges, recursive globs and noninteractive cd.
Fish checks cover a pipe and file output. Dash checks cover assignments and literal
braces. Other entries are descriptive. Full upstream completion scripts, real
kernel and Android builds, login profiles and deployment scripts remain unverified.

Known limitations include partial quoting and splitting semantics, source and
subshell trap inheritance, sparse array limits, extended globs,
namerefs, incomplete option flags in $-, lack of ZLE widgets, Fish event syntax
and universal variables. Builtins and external utilities can differ. Native printf supports common scalar formats, %b, %q and -v, with limited width handling and no time formats. lastpipe is limited to foreground pipelines without job control. Only Linux x86-64 glibc was
verified locally. Check CI for arm64. No musl, BSD, macOS or Android claim.

Reference manuals: [Bash](https://www.gnu.org/software/bash/manual/bash.html),
[Zsh](https://zsh.sourceforge.io/Doc/Release/),
[Fish](https://fishshell.com/docs/current/),
[POSIX shell](https://pubs.opengroup.org/onlinepubs/9799919799/utilities/V3_chap02.html).

### Real scripts · 实测脚本

GNU Make rebuilt Besh with an absolute path to Besh as SHELL and compiler
warnings as errors on Debian 13. The Debian Git completion script
(`/usr/share/bash-completion/completions/git`) loads in Bash 5.2. Besh
handles the multiline function headers but still exits 2 on the C-style
`for ((…))` loop. Do not source a full Bash completion installation in Besh.

实测可用 Besh 驱动 Make 构建本项目。Debian 的 Git 补全脚本仍在 C 风格
循环处解析失败，内置 Git 候选词不能代替完整的 Bash 补全框架。
