"use client"
import {useEffect,useState} from 'react'
import Console from './components/Console'

const repo='https://github.com/Hotsteel2901/besh'
const install='git clone '+repo+'.git\ncd besh && make -j2\n./besh'
const rows=[["Besh · 3fc5723", "1.127", "2.107", "18.698", "3.293"], ["Besh · 0d1562f", "1.118", "2.348", "18.326", "3.148"], ["Bash", "1.822", "2.949", "19.57", "5.854"], ["Zsh", "2.691", "2.925", "21.491", "4.938"], ["Fish", "2.789", "4.961", "16.049", "6.363"]]
export default function Home(){
  const [zh,language]=useState(false)
  const [dark,theme]=useState(false)
  const [copied,copy]=useState(false)
  const t=(en:string,cn:string)=>zh?cn:en
  useEffect(()=>{
    language((localStorage.lang||navigator.language).startsWith('zh'))
    theme(localStorage.theme?localStorage.theme==='dark':matchMedia('(prefers-color-scheme: dark)').matches)
  },[])
  useEffect(()=>{document.documentElement.lang=zh?'zh-CN':'en'},[zh])
  const guide=[
    [t('First script','第一个脚本'),t('Use -c for one command or pass a script path. Quote array expansions to preserve spaces.','用 -c 运行命令，或直接传入脚本路径。数组展开加双引号可保留空格。'),
    "./besh -c 'a=(red blue); for x in \"\u0024{a[@]}\"; do echo \"$x\"; done'"],
    [t('Pipelines and redirection','管道与重定向'),t('Enable pipefail to propagate the last failure. Read PIPESTATUS immediately after the pipeline.','启用 pipefail 以传播最右侧的失败。管道结束后立即读取 PIPESTATUS。'),
    'set -o pipefail\nshopt -s lastpipe\necho hello | read x\necho "$x"\nfalse | true\necho "\u0024{PIPESTATUS[@]}"\nread -r word <<< "hello"\necho "$word"'],
    [t('Builtin index','内建命令索引'),t('Run help for the native registry. Use type to check how a name resolves.','用 help 列出原生注册表，用 type 查看命令的解析结果。'),
    'cd pwd pushd popd dirs\nread mapfile readarray echo printf command\nexport unset readonly declare typeset local\nset shopt setopt unsetopt alias unalias abbr\njobs fg bg wait times trap umask\nsource . eval exec exit shift test [ true false\nbreak continue return builtin type hash help\nhistory fc compgen complete'],
    [t('Configuration and prompt','配置与提示符'),t('Interactive startup reads $XDG_CONFIG_HOME/besh/config (default ~/.config/besh/config), falling back to ~/.beshrc. Keep one active file. History stays in ~/.besh_history.','交互启动优先读取 $XDG_CONFIG_HOME/besh/config，默认 ~/.config/besh/config，缺失时回退到 ~/.beshrc。历史保存在 ~/.besh_history。'),
    'PROMPT="%~ %# "\nsetopt autosuggest syntaxhighlight\nabbr -a gs "git status"\ncomplete -W "build test clean" task'],
    [t('Moving from Bash','从 Bash 迁移'),t('Run scripts under both interpreters in a scratch directory. Compare output, status and files. Check associative arrays and completion options manually.','在临时目录分别运行脚本，对比输出、退出码和文件。手动检查关联数组和补全选项。'),'./besh --mode=bash script.sh'],
    [t('Moving from Zsh','从 Zsh 迁移'),t('Enable recursive paths and implicit cd. Transfer simple hooks as functions. ZLE modules require rewriting.','启用递归路径和隐式 cd。简单钩子可写成函数，ZLE 模块需要重写。'),'./besh --mode=zsh\nchpwd() { pwd; }'],
    [t('Moving from Fish','从 Fish 迁移'),t('Reuse abbreviations and suggestions. Convert Fish functions and set syntax to shell functions and assignments.','沿用缩写和建议，将 Fish 函数及 set 语法转换为 Shell 函数和赋值。'),'./besh --mode=fish\nabbr -a ll "ls -l"'],
    [t('FAQ · Can I change my login shell?','常见问题 · 如何试用？'),t('Start Besh from your current terminal first. Exit with Ctrl-D. The build leaves the system shell untouched. Remove the local binary with make clean.','建议先在当前终端启动 Besh，按 Ctrl-D 退出。构建不会修改默认 Shell。用 make clean 删除本地构建产物。'),'make test']
  ]
  return <div className={dark?'site dark':'site'}>
    <header><a className="brand" href="#home"><i>❯_</i>Besh</a>
      <nav><a href="#install">{t('Install','安装')}</a><a href="#docs">{t('Manual','文档')}</a><a href="#bench">{t('Benchmarks','性能')}</a></nav>
      <div className="tools"><button onClick={()=>{localStorage.lang=zh?'en':'zh';language(!zh)}}>{zh?'EN':'中文'}</button>
      <button aria-label={t('Toggle theme','切换主题')} onClick={()=>{localStorage.theme=dark?'light':'dark';theme(!dark)}}>{dark?'☀':'◐'}</button><a href={repo}>GitHub →</a></div>
    </header>
    <main id="home">
      <div className="hero">
        <div className="intro">
          <div className="label"><span className="dot"/> {t('NATIVE SHELL  /  C  /  GPL-3.0','原生 SHELL  /  C  /  GPL-3.0')}</div>
          <h1>Besh<span>_</span></h1>
          <h2>{t('A shell for the work between builds.','为开发日常而生的 Shell。')}</h2>
          <p>{t('An independent C interpreter for Bash-style scripts, with Zsh-inspired directory tools and Fish-style suggestions as you type.','独立的 C 语言解释器，支持常用 Bash 脚本语法、Zsh 风格的目录管理与 Fish 风格的实时建议。')}</p>
          <div className="actions"><a className="primary" href="#install">{t('Build Besh','构建 Besh')} ↓</a><a href="#docs">{t('Read the manual','阅读手册')} →</a></div>
        </div>
        <div className="demo"><Console zh={zh}/>
          <p>{t('Live C lexer via WebAssembly. Commands run in a limited browser simulator with in-memory files. No host files, fork or exec.','WebAssembly 运行真实 C 词法器。命令由浏览器模拟器在内存文件系统中执行，无法访问本机文件或使用 fork、exec。')}</p>
          <small>↑ ↓ {t('History','历史')}　Tab {t('Complete','补全')}　⇧ ↵ {t('New line','换行')}</small>
        </div>
      </div>
      <div className="ruler"/>
      <section id="install" className="spread"><div><label>01 / {t('SETUP','安装')}</label><h2>{t('Build from source','从源码构建')}</h2>
        <p>{t('Linux · GCC or Clang · GNU Make. Build locally without changing your login shell.','Linux · GCC 或 Clang · GNU Make。本地构建，不更改登录 Shell。')}</p></div>
        <div><div className="code"><pre>{install}</pre><button onClick={async()=>{try{await navigator.clipboard.writeText(install);copy(true)}catch{window.prompt(t('Copy','复制'),install)}}}>{copied?'✓':t('Copy','复制')}</button></div>
        <a href={repo+'/releases'}>{t('Releases','发行记录')} →</a>　<a href={repo+'/archive/refs/heads/main.zip'}>{t('Source ZIP','源码 ZIP')} ↓</a></div>
      </section>
      <section id="docs" className="spread"><div><label>02 / {t('FIELD MANUAL','使用手册')}</label><h2>{t('At the prompt','命令行指南')}</h2>
      <p>{t('These examples run in the native shell. For the playground command list, enter help.','以下示例在原生 Shell 中运行。网页实验室中可输入 help 查看可用命令。')}</p></div>
      <div>{guide.map(([name,body,code])=><details key={name}><summary>{name}</summary><p>{body}</p><pre>{code}</pre></details>)}</div></section>
      <section className="spread"><div><label>03 / {t('COMPATIBILITY','兼容性')}</label><h2>{t('Language boundaries','语义边界')}</h2></div>
      <div>{[
        ['modern / bash',t('Tested examples include indexed arrays, here strings and regex captures. Bash compatibility is partial.','已验证索引数组、Here String 和正则捕获等示例。部分兼容 Bash。')],
        ['posix',t('Brace expansion off by default. No conformance certification.','默认关闭花括号展开，未通过 POSIX 认证。')],
        ['zsh / fish',t('Feature presets only. Zsh enables globstar. Both enable interactive autocd. Native Zsh and Fish grammars are unavailable.','功能预设。Zsh 开启递归通配，两者在交互时开启自动切换目录。尚不支持完整 Zsh 或 Fish 语法。')]
      ].map(([name,body])=><article key={name}><code>{name}</code><p>{body}</p></article>)}</div></section>
      <section className="spread" id="bench"><div><label>04 / {t('MEASUREMENTS','性能测试')}</label><h2>{t('Wall time','实测耗时')}</h2>
      <p>{t('Median in ms · 41 interleaved runs · Debian 13 x86-64. Each run includes process startup.','中位数，单位毫秒。Debian 13 x86-64，交错采样 41 次，均含启动时间。')}</p><a href={repo+'/blob/main/PERFORMANCE.md'}>{t('Method and p95','方法与 P95')} →</a></div>
      <div><table><thead><tr>{['Shell','true','×600','pipe ×10','type ×400'].map(h=><th key={h}>{h}</th>)}</tr></thead><tbody>{rows.map(row=><tr key={row[0]}>{row.map(cell=><td key={cell}>{cell}</td>)}</tr>)}</tbody></table>
      <p>{t('The new build took longer to start, run pipelines and resolve commands in this run. Results vary with host load.','本次测试中新版本启动、管道和命令查询较慢，结果随主机负载变化。')}</p></div></section>
    </main>
    <footer><a href="#home">Besh ↑</a><a href={repo+'/blob/main/CHANGELOG.md'}>{t('Changes','更新日志')}</a><a href={repo+'/blob/main/CONTRIBUTING.md'}>{t('Contribute','参与贡献')}</a><a href={repo+'/blob/main/LICENSE'}>GPL-3.0</a><a href="/besh/arcade/">{t('Arcade','游戏存档')}</a></footer>
  </div>
}
