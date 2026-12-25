# Linux benchmarks · 性能测量

Debian 13 x86-64, AMD EPYC 9V74, two CPU quota, GCC 14.2 -O2,
Bash 5.2.37, Zsh 5.9, Fish 4.0.2. Linux process wall time in ms,
median / nearest-rank p95. Each cell includes launch and wait. One warmup
and 41 measured rounds per shell and workload. Randomized interleaving
(seed 17), empty temporary HOME, LC_ALL=C, identical PATH, stdout to /dev/null.

| Build | true | true ×600 | echo ok &#124; cat ×10 | type cat ×400 |
|---|---:|---:|---:|---:|
| 0d1562f | 1.118 / 3.256 | 2.348 / 4.173 | 18.326 / 34.999 | 3.148 / 10.999 |
| 3fc5723 | 1.127 / 3.102 | 2.107 / 3.580 | 18.698 / 28.068 | 3.293 / 6.487 |
| Bash | 1.822 / 4.053 | 2.949 / 4.989 | 19.570 / 32.494 | 5.854 / 11.172 |
| Zsh | 2.691 / 5.700 | 2.925 / 4.650 | 21.491 / 34.874 | 4.938 / 9.246 |
| Fish | 2.789 / 6.176 | 4.961 / 10.132 | 16.049 / 23.845 | 6.363 / 15.030 |

复现时分别构建两个提交，将旧版可执行文件复制到 /tmp/base，然后在新版目录运行
`python3 tests/bench.py /tmp/base ./besh bash zsh fish`。见[采样汇总](tests/benchmark-linux.txt)。
Fish 使用独立解包的 Debian 可执行文件和 -N，比较的是具体工作负载，包括各自实现的 type 命令开销。

gprof on the baseline loop of 200,000 type invocations recorded 402,001 calls to
brace_rec and split_ifs each. The evaluator now borrows AST strings, skips those
paths for plain words and avoids repeated identical PIPESTATUS writes.
Builtin workload median fell 10.3%. Pipeline, startup and lookup medians
rose 2.0%, 0.8% and 4.6%. These small differences are sensitive to host load.
No cold-cache or universal performance claim is implied. The subsequent
background PID fix does not occur in these foreground workloads.

wait4 reported the same 10240 KiB high-water mark for every process, consistent
with inherited launcher memory. It is unsuitable for shell RSS comparisons.
Long-session RSS and interactive latency were not established by this harness.
