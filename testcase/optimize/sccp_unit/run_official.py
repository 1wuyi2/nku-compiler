#!/usr/bin/env python3
"""Independent SCCP regression; the official optimize_test.py is unchanged."""
from pathlib import Path
import subprocess
import tempfile
import re

ROOT = Path.cwd()

def run_checked(args, **kwargs):
    return subprocess.run(args, check=True, capture_output=True, timeout=60, **kwargs)

def normalized(data):
    return [line.split() for line in data.decode().splitlines()]

def main():
    suite = ROOT / 'testcase/optimize/sccp'
    assert (ROOT / 'bin/compiler').is_file(), 'Build with make -j2 first.'
    with tempfile.TemporaryDirectory(prefix='lab4_sccp_') as tmp:
        folder = Path(tmp)
        for source in sorted(suite.glob('*.sy')):
            expected = source.with_suffix('.out').read_bytes()
            stdin = source.with_suffix('.in')
            input_data = stdin.read_bytes() if stdin.exists() else b''
            results = {}
            counts = {}
            for opt in ('O0','O1'):
                ll = folder / f'{source.stem}_{opt}.ll'
                exe = folder / f'{source.stem}_{opt}'
                run_checked([str(ROOT/'bin/compiler'),'-llvm','-o',str(ll),'-'+opt,str(source)])
                run_checked(['clang-15','-static','-w',str(ll),str(ROOT/'lib/libsysy_x86.a'),'-o',str(exe)])
                p = subprocess.run([str(exe)],input=input_data,capture_output=True,timeout=10)
                assert p.returncode >= 0, f'{source.name} {opt}: terminated by signal {-p.returncode}'
                output = p.stdout
                if output and not output.endswith(b'\n'):
                    output += b'\n'
                output += str(p.returncode).encode() + b'\n'
                assert normalized(output) == normalized(expected), f'{source.name} {opt}: differs from official answer'
                results[opt] = (p.stdout,p.returncode)
                ir = ll.read_text()
                counts[opt] = (len(ir.splitlines()),len(re.findall(r'(?m)^\s*br\s+i1\b',ir)))
            assert results['O0'] == results['O1'], f'{source.name}: O0/O1 mismatch'
            assert counts['O1'][1] < counts['O0'][1], f'{source.name}: no conditional branches eliminated'
            if source.stem == 'sccp2':
                assert counts['O1'][1] == 0, 'sccp2 still has conditional branches'
            print(f'PASS {source.name}: O0/O1 correct; IR lines {counts["O0"][0]} -> {counts["O1"][0]}, br i1 {counts["O0"][1]} -> {counts["O1"][1]}')
            baseline = Path('/tmp/lab4_sccp_baseline') / f'{source.stem}_O1.ll'
            if baseline.is_file():
                old = baseline.read_text()
                old_branches = len(re.findall(r"(?m)^\s*br\s+i1\b", old))
                print(f'  Old O1 -> new O1: IR lines {len(old.splitlines())} -> {counts["O1"][0]}, br i1 {old_branches} -> {counts["O1"][1]}')
        assert len(list(suite.glob('*.sy'))) == 2, 'Expected the two official SCCP cases'
    print('Official SCCP: 2/2 PASS')

if __name__ == '__main__':
    main()
