#!/usr/bin/env python3
"""End-to-end TCO tests: SysY -> IR -> clang -> executable."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
CASES = [
    ('sum', '''int sum(int n,int s){if(n==0)return s;return sum(n-1,s+n);}
int main(){putint(sum(1000,0));putch(10);return 0;}
''', 'sum', False, '500500\n'),
    ('swap', '''int swap(int a,int b,int n){if(n==0)return a;return swap(b,a,n-1);}
int main(){putint(swap(12,21,9));putch(10);return 0;}
''', 'swap', False, '21\n'),
    ('multiple', '''int step(int n,int s){if(n==0)return s;if(n%2==0)return step(n-1,s+2);return step(n-1,s+1);}
int main(){putint(step(10,0));putch(10);return 0;}
''', 'step', False, '15\n'),
    ('void_side_effect', '''int g=0;
void bump(int n){if(n==0)return;g=g+1;bump(n-1);return;}
int main(){bump(12);putint(g);putch(10);return 0;}
''', 'bump', False, '12\n'),
    ('float', '''float stepf(int n,float x){if(n==0)return x;return stepf(n-1,x+0.5);}
int main(){if(stepf(4,1.0)==3.0)putint(1);else putint(0);putch(10);return 0;}
''', 'stepf', False, '1\n'),
    ('non_tail', '''int fact(int n){if(n<=1)return 1;return n*fact(n-1);}
int main(){putint(fact(6));putch(10);return 0;}
''', 'fact', True, '720\n'),
    ('pointer_parameter', '''int walk(int a[],int n,int s){if(n==0)return s;return walk(a,n-1,s+a[n-1]);}
int main(){int a[3]={1,2,3};putint(walk(a,3,0));putch(10);return 0;}
''', 'walk', True, '6\n'),
]
STRESS = ('deep', '''int count(int n,int s){if(n==0)return s;return count(n-1,s+1);}
int main(){putint(count(300000,0));putch(10);return 0;}
''', 'count', False, '300000\n')


def command(args, timeout=30):
    p = subprocess.run([str(a) for a in args], cwd=ROOT, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise RuntimeError(f'Command failed ({p.returncode}): {args}\n{p.stdout}\n{p.stderr}')
    return p.stdout


def body(ir, name):
    m = re.search(r'^\s*define\b[^\n]*@' + re.escape(name) + r'\s*\([^\n]*\)\s*\{(.*?)^\s*\}', ir, re.M | re.S)
    if not m:
        raise AssertionError(f'Cannot find function {name} in generated IR')
    return m.group(1)


def check(case, tmp, modes):
    label, src, fn, keep, expected = case
    sy = tmp / (label + '.sy'); sy.write_text(src)
    for mode in modes:
        ll = tmp / f'{label}_{mode}.ll'
        exe = tmp / f'{label}_{mode}'
        command([ROOT / 'bin/compiler', '-llvm', '-o', ll, '-' + mode, sy])
        ir = ll.read_text(); code = body(ir, fn)
        has_self = bool(re.search(r'\bcall\b[^\n]*@' + re.escape(fn) + r'\s*\(', code))
        if mode == 'O1':
            assert has_self == keep, f'{label}: unexpected self-call presence: {has_self}'
            if not keep:
                assert re.search(r'\bphi\b', code), f'{label}: expected parameter Phi'
        else:
            assert has_self, f'{label}: O0 unexpectedly removed recursion'
        command(['clang-15', '-O0', '-Wno-override-module', '-static', ll, ROOT / 'lib/libsysy_x86.a', '-o', exe])
        out = command([exe], timeout=10)
        assert out == expected, f'{label}/{mode}: expected {expected!r}, got {out!r}'
    print(f'{label}: PASS ({"/".join(modes)})')


def main():
    with tempfile.TemporaryDirectory(prefix='lab4-tco-') as d:
        tmp = Path(d)
        for case in CASES:
            check(case, tmp, ('O0', 'O1'))
        check(STRESS, tmp, ('O1',))
    print('TCO end-to-end: 8/8 PASS')


if __name__ == '__main__':
    main()
