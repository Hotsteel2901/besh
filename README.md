# Besh

[官网与实验室](https://hotsteel2901.github.io/besh/) · [English](README.en.md) · [性能数据](PERFORMANCE.md) · [更新日志](CHANGELOG.md) · [贡献](CONTRIBUTING.md) · [安全报告](SECURITY.md)

Besh 是用 C 实现的独立 Shell。它原生解析并执行一部分 Bash 语法，提供目录栈、按历史建议输入、实时词法高亮和可编程补全。适合在独立终端中试用。需要完整 Bash 语义的生产脚本请先做差分验证。

## 在 Linux 上试用

需要 Git、GNU Make、GCC 或 Clang 和 libc 开发头文件。Shell 本身不依赖 Node 或其他解释器。

~~~sh
git clone https://github.com/Hotsteel2901/besh.git
cd besh
make -j2
./besh -c 'echo {05..1..2}'
./besh -c 'for ((i=0; i<3; i++)); do echo "$i"; done'
./besh
~~~

按 Ctrl-D 退出。直接运行 ./besh script.sh arg 可传入脚本和位置参数。若需安装到个人目录，先检查目标不存在，再执行以下命令。

~~~sh
mkdir -p "$HOME/.local/bin"
test ! -e "$HOME/.local/bin/besh" && install -m755 besh "$HOME/.local/bin/besh"
~~~

升级前保留旧二进制与配置。工作树干净时执行 git pull --ff-only，再 make clean && make && make test。确认新版本通过自己的脚本后手动替换已安装的文件。卸载只需删除自己安装的 besh 文件，仓库内执行 make clean。以上步骤不调用 chsh。

## 脚本速查

~~~sh
set -o pipefail
false | true
echo "${PIPESTATUS[@]}"

[[ build42 =~ ([a-z]+)([0-9]+) ]]
echo "${BASH_REMATCH[2]}"
mapfile -t lines <<< $'a b\nc'
for line in "${lines[@]}"; do echo "$line"; done

trap 'echo "exit=$?"' EXIT
~~~

- printf 支持常见数字、字符串、%b、%q 和 -v 变量赋值。command -v 可查询命令，type -t 返回类别。
- 开启 shopt -s lastpipe 后，无作业控制的前台管道可在当前 Shell 执行最后一级，例如 echo hello | read x。
- 管道结束后立即读取 PIPESTATUS。后续简单命令将它更新为单个状态。
- mapfile 与 readarray 支持 -t、-d、-n、-s、-O。分隔符为单字节。内建索引用 help 查询，外部命令用 type 查询。
- set +B 关闭花括号展开，set -B 开启。花括号乘积受参数数目、内存和层数限制。hash -r 清空命令缓存，hash -t cat 查看条目，set +h 关闭缓存使用。
- shopt -s 可开启 globstar、dotglob、nullglob、lastpipe、inherit_errexit。ERR、DEBUG、RETURN 在部分执行点支持，函数跟踪用 set -E 或 set -T。复杂嵌套和子 Shell 行为仍需逐例比较。

## 配置、交互与迁移

启动交互终端时优先读取 $XDG_CONFIG_HOME/besh/config（默认 ~/.config/besh/config），文件缺失时才读取 ~/.beshrc。升级前检查是否已有两个文件。历史默认在 ~/.besh_history，正常退出追加本次新增记录。history -w 会重写文件。请避免在命令行输入密钥。非交互文件和 -c 不加载交互配置。

~~~sh
PROMPT="%~ %# "
setopt syntaxhighlight autosuggest
abbr -a gs "git status"
complete -W "build clean test" task
complete -o nospace -W "dev/ docs/" jump
preexec() { echo "run $1"; }
~~~

右键或 Tab 接受完整建议，Ctrl-F 接受一个字符簇，Alt-F 接受一个词。无建议时 Tab 触发补全。Ctrl-R 搜索，Ctrl-W 删除前一个词。括号粘贴把换行转成空格，等待确认后执行。路径、组合音标、旗帜和部分 ZWJ 表情有专门处理，未实现完整 Unicode 分段标准。

| 启动参数 | 默认设置及迁移边界 |
|---|---|
| --mode=modern | 默认。交互启用建议、高亮、自动切目录和递归通配。脚本默认关闭后两者。 |
| --mode=bash | 关闭上述交互默认增强。先在临时目录与 Bash 比较输出、状态和文件。 |
| --mode=posix | 关闭花括号展开，命令替换继承 errexit。仍能解析扩展语法，未经 POSIX 认证。 |
| --mode=zsh | 默认递归通配。交互可使用 precmd、preexec、chpwd 函数。ZLE、glob qualifiers、全局别名需要重写。 |
| --mode=fish | 交互建议、缩写与自动切目录。将 set 和 function/end 转换为赋值及 name() { ...; }。不加载 config.fish。 |

模式参数放在 -c 或脚本路径之前。所有预设共享解释器，可读取 BESH_MODE。Bash 关联数组、nameref、完整 extglob、完整补全选项族和作业控制仍有缺口。不要直接导入其他 Shell 的整份启动文件。旧版脚本若依赖隐式目录切换或 **，可在脚本中显式 setopt autocd globstar。

## 验证与排障

运行 make test，再安装 Python 3、Git、Bash、Dash、Zsh、Fish 和 C 编译器后执行 make test-compat。内存检查使用 make test-asan。交互异常可先用空的临时 HOME 与 XDG_CONFIG_HOME 试运行，再逐条恢复自己的配置。命令缓存过期可用 hash -r。浏览器只共用 C 词法器，执行环境见 [Web 说明](web/README.md)。

[架构与测试](CONTRIBUTING.md) · [兼容验证](COMPATIBILITY.md) · [GPL v3](LICENSE)
