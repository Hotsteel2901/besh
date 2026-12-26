"""Run isolated, reproducible differential and malformed-input cases."""
import os
from pathlib import Path
import random
import shutil
import subprocess
import tempfile

exe = str(Path(os.environ.get("BESH", "./besh")).resolve())
rng = random.Random(42)
checks = 0


def run(shell, script):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        (root / "src").mkdir()
        for i in range(16):
            (root / ("src/" if i else "") / f"test{i}.c").touch()
        (root / ".hidden").touch()
        (root / "src/loop").symlink_to(root, target_is_directory=True)
        env = dict(HOME=work, PATH='/usr/bin:/bin', LC_ALL='C',
                   ASAN_OPTIONS='detect_leaks=1', UBSAN_OPTIONS='halt_on_error=1')
        p = subprocess.run([*shell, "-c", script], cwd=work, capture_output=True,
                           timeout=4, env=env)
        files = {str(f.relative_to(root)): f.read_bytes()
                 for f in root.rglob('*') if f.is_file()}
        assert p.returncode >= 0 and b'Sanitizer' not in p.stderr, (script, p.stderr)
        return p.returncode, p.stdout, p.stderr, files


def check(script, ref=('bash', '--norc', '--noprofile'), mode='bash'):
    global checks
    a = run(ref, script)
    b = run([exe, '--mode='+mode], script)
    assert a == b, (script, a[:3], b[:3], a[3].get('out'), b[3].get('out'))
    checks += 1


for script in [
    "if ! false 2>/dev/null; then echo negated; fi",
    r"echo $'hello\nworld\t\x41\101'",
    'x=abc; cat <<< "$x"',
    'read -r a b <<< "first second"; echo "$b"',
    'mapfile -t a <<< "two words"; echo "\u0024{a[0]}"',
    """readarray -t -s 1 -n 2 a <<< $'a\\nb\\nc\\nd'; echo "\u0024{a[@]}" """,
    '[[ foo12 =~ ([a-z]+)([0-9]+) ]]; echo "\u0024{BASH_REMATCH[@]}"',
    '[[ fo =~ (f)(b)? ]]; echo "\u0024{#BASH_REMATCH[@]}"; [[ a =~ b ]]; echo "\u0024{#BASH_REMATCH[@]}"',
    'false | true | false; echo "\u0024{PIPESTATUS[@]}"; echo "\u0024{PIPESTATUS[@]}"',
    'set -o pipefail; false | true',
    'x=$(false)',
    'set -e; x=$(false; echo ok); echo "$x"',
    'set -e; shopt -s inherit_errexit; x=$(false; echo ok); echo bad',
    'set +B; echo {1..3}; set -B; echo {05..1..2} {z..w} {1..4..2}',
    'shopt -s nullglob; echo missing*',
    'shopt -s dotglob; echo *',
    'shopt -s globstar; echo **/*.c',
    'set -e; true && false; echo bad',
    'set -e; false && true; echo ok',
    'set -e; for x in 1 2; do false; echo bad; done',
    """trap 'echo bye:$?' EXIT; exit 9; echo bad""",
    """trap 'echo error:$?' ERR; false || true; false; echo end""",
    """trap 'echo trace' DEBUG; echo one; echo two""",
    """set -T; trap 'echo return' RETURN; f(){ echo body; }; f""",
    """set -E; trap 'echo fail' ERR; f(){ false; echo body; }; f""",
    'sleep 0.05 & pid=$!; wait "$pid"; test "$pid" = "$!"',
    'while read -r x; do echo "$x"; done <<< "one two"',
    'cat <<< "' + 'a'*12000 + '"',
    "shopt -s lastpipe; echo payload | read x; echo $x",
    'shopt -s lastpipe; false | true; echo "\u0024{PIPESTATUS[@]}"',
    'shopt -s lastpipe; echo ok | while read x; do y=$x; done; echo "$y"',
    'f(){ echo function; }; f > out; cat out',
    r"""printf -v x '%04d' 8; printf '%s %q %x\n' "$x" 'a b' 31""",
    r"""printf '%.2f\n' 1.25 2.75; printf '%b' 'end\n'""",
    'command -v echo; command -v cat; type -t printf; type -t cat',
    'echo(){ printf fake; }; command echo real',
    'echo "$-"; set -ET; echo "$-"; set +hB; echo "$-"',
    'echo "\u0024{99999999999999999999999999}"',
    'test "$BASHPID" = "$$"; echo $?; echo "$LINENO"',
    'f ()\n{\necho called\n}\necho ready\nf',
    'function f()\n{ echo yes; }\nf',
    "hash cat; hash -t cat; hash -r",
    "builtin echo yes; eval 'echo hello'",
    "export TEST_VALUE=42; printenv TEST_VALUE > out; echo err >&2; cat out",
    'echo $((2**20)) $((8 / -1)) $((1<<65))',
    'f(){ echo "$1"; }; f hello | cat > out; cat out',
    'a=(' + ' '.join(str(i) for i in range(250)) + '); echo "\u0024{#a[@]}"',
    'git init -q; git rev-parse --is-inside-work-tree; git status --porcelain',
    'echo "int main(void){return 0;}" > sample.c; cc -fsyntax-only sample.c',
]:
    check(script)

for _ in range(80):
    x, y, z = rng.sample(range(2, 30), 3)
    check(f'echo $((({x}+{y})*{z})) {{{x}..{y}..{z}}}')
for i in range(32):
    rc, out, err, _ = run([exe], 'echo unsafe; echo '+rng.choice(["'", '"'])+'a'*i)
    assert rc == 2 and not out and err
    checks += 1
for invalid in ['echo $(abc', 'cat <(echo test', 'echo \u0024{bad', '[[ 1 == 1', 'echo x 9999999999999999999999>file']:
    rc, out, err, files = run([exe], 'echo unsafe; '+invalid)
    assert rc == 2 and not out and err and 'file' not in files, (invalid, rc, out, err)
    checks += 1
rc, out, err, files = run([exe], 'set -u; echo "$absent" > out; echo unsafe')
assert rc != 0 and not out and b'unbound' in err and 'out' not in files
checks += 1
for name, args, samples in [
    ('dash', [], ['echo {1..3}', 'x=value; echo "$x"']),
    ('zsh', ['-f', '-o', 'autocd'], ['echo {5..1}', 'echo **/*.c', 'src 2>/dev/null; echo $?; echo *.c']),
    ('fish', ['-N'], ['echo hello | cat', 'echo hello > out; cat out']),
]:
    path = shutil.which(name)
    if not path:
        raise SystemExit('Required reference missing: '+name)
    for case in samples:
        check(case, [path, *args], 'posix' if name=='dash' else name)
for script in [
    'for ((i=0,j=7; i<4; i++, j-=2)); do echo "$i $j"; done',
    'for ((i=0; i<5; ++i)); do ((i==2)) && continue; echo "$i"; done',
    'for ((;;)); do echo hit; break; done',
    'a=(a b c); for ((i=0; i<${#a[@]}; i++)); do echo "$i"; done',
    'for ((i=2; i; --i)); do for ((j=1; j<=2; j++)); do echo $i:$j; done; done > out; cat out',
    '((a=b=4)); ((a*=3)); echo "$a $b"; ((a==12)); echo $?',
    'x=0; echo $((0 && ++x)) $((1 || ++x)) $((1 ? 42 : 1/0)) "$x"',
    'x=3; echo $((x++)) $((++x)) $((x<<=1)) $((x^=3))',
    'echo $((2**3**2)) $((1+$((2+3)))) $((5+(3<<2)))',
    'x="--one --two"; y=$x; echo "$y"',
    'z=foo y=$z; echo "$y"',
    'x="a *.c"; y=$x; echo "$y"',
    'temp=first temp=last printenv temp; echo "${temp-none}"',
    'temp=outer; f(){ echo "$temp"; }; temp=inner f; echo "$temp"; printenv temp; echo $?',
    'export A=before; A=after true; printenv A',
    'x=ok > out; cat out; echo "$x"',
    'echo data | \\\n while read x; do echo "$x"; done',
    'false &&\n echo bad\necho ok',
    'echo a |\n cat',
    'complete -o bashdefault -o default -o nospace -F cb demo; complete -p demo',
]:
    check(script)
for bad in ['for ((i=0;i<3)); do echo bad; done', 'for ((i=0;i<3;i++;)); do echo bad; done',
            'echo bad |', 'echo bad &&']:
    rc, out, err, _ = run([exe], bad)
    assert rc == 2 and not out and err, (bad, rc, out, err)
    checks += 1
for expr in ['1/0', '1+'*8, '('*140 + '1' + ')'*140]:
    rc, out, err, _ = run([exe], 'echo $((' + expr + '))')
    assert rc and not out and b'arithmetic' in err, (expr, rc, out, err)
    checks += 1

print('Differential and malformed input checks:', checks)

# Exercise the script stream reader separately from -c, across MAX_LINE.
with tempfile.TemporaryDirectory() as work:
    script = Path(work) / 'long-line.sh'
    script.write_text('echo "' + 'A' * 86000 + '"\necho done\n')
    p = subprocess.run([exe, script], capture_output=True, timeout=5)
    assert (p.returncode, p.stderr, p.stdout) == (0, b'', b'A'*86000 + b'\ndone\n')
    print('Long physical script line: PASS')
    for header in ['f ()', 'f()', 'function f', 'function f()']:
        script.write_text(header + '\n# keep this comment\n{\necho called\n}\necho ready\nf\n')
        p = subprocess.run([exe, script], capture_output=True, timeout=5)
        assert (p.returncode, p.stderr, p.stdout) == (0, b'', b'ready\ncalled\n'), (header, p)
    print('Multiline function definitions: PASS (4)')

rc, out, err, _ = run([exe], '[')
assert rc == 2 and not out and b'missing' in err
print('Missing bracket diagnostic: PASS')
