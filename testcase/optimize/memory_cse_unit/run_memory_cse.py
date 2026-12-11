#!/usr/bin/env python3
"""End-to-end MemoryCSE tests; original official tests remain untouched."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
# label, program, expected stdout, function, IR pattern, expected O1 count, stdin
CASES = [
    ('repeat_load', '''int f(int a[],int i){int x=a[i];int y=a[i];return x+y;}
int main(){int a[2]={3,7};putint(f(a,1));putch(10);return 0;}
''', '14\n', 'f', r'\bload i32\b', 1, ''),
    ('store_forward', '''int f(int a[]){a[0]=42;return a[0];}
int main(){int a[1]={0};putint(f(a));putch(10);return 0;}
''', '42\n', 'f', r'\bload i32\b', 0, ''),
    ('disjoint_store', '''int f(int a[]){int x=a[0];a[1]=10;int y=a[0];return x+y;}
int main(){int a[2]={3,7};putint(f(a));putch(10);return 0;}
''', '6\n', 'f', r'\bload i32\b', 1, ''),
    ('may_alias', '''int f(int a[],int b[]){int x=a[0];b[0]=10;int y=a[0];return x+y;}
int main(){int a[1]={3};int b[1]={7};putint(f(a,b));putch(32);putint(f(a,a));putch(10);return 0;}
''', '6 13\n', 'f', r'\bload i32\b', 2, ''),
    ('pure_call', '''int square(int x){return x*x;}
int f(int x){int a=square(x);int b=square(x);return a+b;}
int main(){putint(f(5));putch(10);return 0;}
''', '50\n', 'f', r'\bcall\b[^\n]*@square\(', 1, ''),
    ('impure_call', '''int g=0;int bump(){g=g+1;return g;}
int f(){int a=bump();int b=bump();return a+b;}
int main(){putint(f());putch(10);return 0;}
''', '3\n', 'f', r'\bcall\b[^\n]*@bump\(', 2, ''),
    ('call_clobber', '''void write(int a[]){a[0]=10;}
int f(int a[],int b[]){int x=a[0];write(b);int y=a[0];return x+y;}
int main(){int a[1]={3};putint(f(a,a));putch(10);return 0;}
''', '13\n', 'f', r'\bload i32\b', 2, ''),
    ('disjoint_call', '''int g=3;int h=0;void write(){h=10;}
int f(){int x=g;write();int y=g;return x+y;}
int main(){putint(f());putch(10);return 0;}
''', '6\n', 'f', r'\bload i32\b', 1, ''),
    ('io_clobber', '''int f(int a[]){int x=a[0];getarray(a);int y=a[0];return x+y;}
int main(){int a[1]={3};putint(f(a));putch(10);return 0;}
''', '13\n', 'f', r'\bload i32\b', 2, '1 10\n'),
    ('io_repeat', '''int main(){putint(5);putint(5);putch(10);return 0;}
''', '55\n', 'main', r'\bcall\b[^\n]*@putint\(', 2, ''),
    ('tensor', '''void inc(tensor int a[][2]){a=a+1;}
int main(){tensor int a[2][2]={{1,2},{3,4}};inc(a);putint(a[1][0]);putch(10);return 0;}
''', '4\n', None, None, None, ''),
]

def command(args, stdin='', timeout=30):
    p = subprocess.run([str(x) for x in args], cwd=ROOT, input=stdin,
                       capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise RuntimeError(f'Command failed ({p.returncode}): {args}\n{p.stdout}\n{p.stderr}')
    return p.stdout

def body(ir, fn):
    m = re.search(r'^\s*define\b[^\n]*@' + re.escape(fn) + r'\s*\([^\n]*\)\s*\{(.*?)^\s*\}', ir, re.M | re.S)
    if not m:
        raise AssertionError(f'Function {fn} not found in IR')
    return m.group(1)

def check(case, tmp):
    label, src, expected, fn, pattern, count, stdin = case
    sy = tmp / f'{label}.sy'
    sy.write_text(src)
    results = {}
    for mode in ('O0', 'O1'):
        ll = tmp / f'{label}_{mode}.ll'
        exe = tmp / f'{label}_{mode}'
        command([ROOT / 'bin/compiler', '-llvm', '-o', ll, '-' + mode, sy])
        if fn and mode == 'O1':
            actual = len(re.findall(pattern, body(ll.read_text(), fn)))
            assert actual == count, f'{label}: expected {count} matching IR instructions, got {actual}\n{body(ll.read_text(), fn)}'
        command(['clang-15', '-O0', '-Wno-override-module', '-static', ll,
                 ROOT / 'lib/libsysy_x86.a', '-o', exe])
        results[mode] = command([exe], stdin, timeout=10)
        assert results[mode] == expected, f'{label}/{mode}: expected {expected!r}, got {results[mode]!r}'
    assert results['O0'] == results['O1']
    print(f'{label}: PASS (O0/O1)')

def main():
    with tempfile.TemporaryDirectory(prefix='lab4-memory-cse-') as d:
        for case in CASES:
            check(case, Path(d))
    print(f'MemoryCSE end-to-end: {len(CASES)}/{len(CASES)} PASS')

if __name__ == '__main__':
    main()
