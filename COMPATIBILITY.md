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
| custom completion | complete | compsys | complete | -A, -W, -F, -o nospace/default/bashdefault subset |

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
(`/usr/share/bash-completion/completions/git`) loads without diagnostics in
Bash 5.2 and Besh. Both print the same registration for `complete -p git`.
Calling its wrapper directly for `git che` returns checkout, cherry-pick and
cherry in Bash but no candidates in Besh. The editor can fall back to its own
developer word lists for `-o bashdefault`. This is a subset of Bash fallback
behavior. Tab passes command, current word and previous word to callbacks
alongside COMP_WORDS, COMP_LINE, COMP_POINT (byte offset) and COMP_CWORD.
Standalone compgen keeps Besh's single prefix argument convention.
Completion functions are trusted user code.

实测可用 Besh 驱动 Make 构建本项目。Debian 的 Git 补全脚本能加载并注册规则，
但直接调用其函数补全 git che 时仍无结果。Tab 可以通过 bashdefault 回退到
内置开发工具候选表。建议在临时 HOME 下验证第三方配置。

### Arithmetic · 算术

Arithmetic expansion, commands and C-style loops share a bounded scalar evaluator.
It supports integer assignments, increments, compound operations, comma, ternary,
short circuiting and nested expressions. It does not implement arbitrary bases,
recursive evaluation of variable contents or direct array subscripts. Use
explicit parameter expansion for array lengths. A loop's continue path runs
the update clause before testing the condition again.
