#!/usr/bin/env python3
"""Lab4 final acceptance: no source changes. Run from the repository root."""
import argparse
import csv
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

BASE = '2434fb8ea3d40ef128f0349c328acadb065d25a0'
UNIT = [
    ('sccp_unit/constant_eval.cpp', 'all 28 assertions PASS'),
    ('sccp_unit/solver_test.cpp', 'all 7 test scenarios PASS'),
    ('sccp_unit/transform_test.cpp', 'all 6 test scenarios PASS'),
    ('tco_unit/recognizer_test.cpp', 'all 9 test scenarios PASS'),
    ('tco_unit/transform_test.cpp', 'all 6 test scenarios PASS'),
    ('alias_unit/alias_test.cpp', 'all 8 test scenarios PASS'),
    ('effects_unit/effects_test.cpp', 'all 8 test scenarios PASS'),
    ('memory_cse_unit/memory_cse_test.cpp', 'all 10 test scenarios PASS'),
]
END_TO_END = [
    ('sccp_unit/run_official.py', 'Official SCCP: 2/2 PASS'),
    ('tco_unit/run_tco.py', 'TCO end-to-end: 8/8 PASS'),
    ('memory_cse_unit/run_memory_cse.py', 'MemoryCSE end-to-end: 11/11 PASS'),
]
EXTRA = [
    ('gvn', 'int f(int a,int b,int c){int x=a+b;if(c){putint(x);return a+b;}return x;}\nint main(){putint(f(3,4,1));putch(32);putint(f(3,4,0));putch(10);return 0;}\n', '77 7\n0\n'),
    ('gcm', 'int f(int n,int a,int b){int s=0;int i=0;while(i<n){s=s+a*b;i=i+1;}return s;}\nint main(){putint(f(5,2,3));putch(10);return 0;}\n', '30\n0\n'),
    ('array', 'int f(int a[][3]){a[1][2]=9;return a[0][1]+a[1][2];}\nint main(){int a[2][3]={{1,2,3},{4,5,6}};putint(f(a));putch(10);return 0;}\n', '11\n0\n'),
    ('tensor_elementwise', 'int main(){tensor int a[2][2]={{1,2},{3,4}};tensor int b[2][2]={{5,6},{7,8}};a=a+b;putint(a[0][1]);putch(32);putint(a[1][1]);putch(10);return 0;}\n', '8 12\n0\n'),
    ('tensor_matmul', 'int main(){tensor int a[2][2]={{1,2},{3,4}};tensor int b[2][2]={{5,6},{7,8}};tensor int c[2][2];c=a@b;putint(c[0][0]);putch(32);putint(c[1][1]);putch(10);return 0;}\n', '19 50\n0\n'),
    ('tensor_dynamic', 'void inc(tensor int a[][2]){a=a+1;}\nint main(){tensor int a[2][2]={{1,2},{3,4}};tensor int b[3][2]={{5,6},{7,8},{9,10}};inc(a);inc(b);putint(a[1][0]);putch(32);putint(b[2][1]);putch(10);return 0;}\n', '4 11\n0\n'),
    ('tensor_float', 'int main(){tensor float a[2]={1.5,2.5};a=a+0.5;if(a[0]==2.0 && a[1]==3.0)putint(1);else putint(0);putch(10);return 0;}\n', '1\n0\n'),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--skip-build', action='store_true', help='Use existing objects (not a clean acceptance)')
    parser.add_argument('--run-timeout', type=int, default=60)
    args = parser.parse_args()
    if args.jobs < 1 or args.run_timeout < 1:
        parser.error('positive jobs and timeout required')
    root = Path.cwd().resolve()
    if not (root/'middleend/pass/memory_cse.cpp').is_file() or not (root/'Makefile').is_file():
        parser.error('Run from the Lab4 repository root')
    for cmd in ('git','make','g++','clang-15','diff'):
        if not shutil.which(cmd):
            parser.error(f'Missing required tool: {cmd}')
    out = Path(tempfile.mkdtemp(prefix='lab4-final-'))
    print(f'Acceptance logs: {out}', flush=True)
    failures = []
    stats = []
    checks = []
    suite = root/'testcase/optimize'
    compiler = root/'bin/compiler'
    lib = root/'lib/libsysy_x86.a'
    verifier = shutil.which('opt-15')
    print('IR verifier:', verifier or 'clang-15 compilation only (opt-15 unavailable)', flush=True)

    def run(cmd, name, *, cwd=root, timeout=120, stdin=None, allow_exit=False):
        cmd = [str(x) for x in cmd]
        log = out/(name+'.log')
        log.parent.mkdir(parents=True, exist_ok=True)
        try:
            p = subprocess.run(cmd, cwd=cwd, input=stdin if stdin is not None else b'', capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired as exc:
            log.write_bytes(('TIMEOUT: '+repr(cmd)+'\n').encode()+(exc.stdout or b'')+b'\n'+(exc.stderr or b''))
            raise RuntimeError(f'timeout: {name}; {log}') from exc
        log.write_bytes(('COMMAND: '+repr(cmd)+'\nEXIT: '+str(p.returncode)+'\nSTDOUT:\n').encode()+p.stdout+b'\nSTDERR:\n'+p.stderr)
        if p.returncode < 0 or (p.returncode != 0 and not allow_exit):
            raise RuntimeError(f'exit {p.returncode}: {name}; {log}')
        return p

    def check(name, fn):
        try:
            fn()
        except Exception as exc:
            failures.append((name, str(exc)))
            checks.append((name, 'FAIL'))
            print(f'FAIL {name}: {exc}', flush=True)
            return False
        checks.append((name, 'PASS'))
        print(f'PASS {name}', flush=True)
        return True

    def require(cond, msg):
        if not cond:
            raise RuntimeError(msg)

    def git_check():
        branch = run(['git','branch','--show-current'],'git_branch').stdout.decode().strip()
        head = run(['git','rev-parse','HEAD'],'git_head').stdout.decode().strip()
        print(f'Branch: {branch}; HEAD: {head}', flush=True)
        require(branch == 'lab4', 'Not on lab4')
        run(['git','merge-base','--is-ancestor',BASE,'HEAD'],'git_ancestor')
        run(['git','diff','--check',BASE,'HEAD'],'git_diff_check')
        run(['git','diff','--check'],'git_worktree_check')
        run(['git','diff','--cached','--check'],'git_index_check')
        protected = ['frontend','backend','interfaces','lib','Makefile','main.cpp','test.py','optimize_test.py','testcase/functional','testcase/lexer','testcase/parser','testcase/semant']
        protected += ['testcase/optimize/'+d for d in ('basic_mem2reg','mem2reg','eliUnreachablebb','scalar_cse','sccp','adce','scalar_licm')]
        run(['git','diff','--exit-code',BASE,'--',*protected],'git_protected')
        # No uncommitted tracked code during final acceptance.
        run(['git','diff','--exit-code','HEAD','--'],'git_tracked_clean')
        status = run(['git','status','--short'],'git_status').stdout.decode()
        if status: print('Untracked files (not included in acceptance commit):\n'+status, flush=True)

    if not check('Git baseline and protected files', git_check):
        print(f'FINAL: BLOCKED; see {out}', flush=True)
        return 1
    if not args.skip_build:
        if not check('clean build', lambda: (run(['make','clean'],'clean'),run(['make',f'-j{args.jobs}'],'build',timeout=1800))):
            print(f'FINAL: BLOCKED; see {out}', flush=True)
            return 1
    else:
        print('WARNING: clean build skipped', flush=True)
    if not compiler.is_file() or not lib.is_file():
        print('FINAL: BLOCKED; compiler or x86 runtime missing', flush=True)
        return 1

    def official_default():
        # Run the unmodified official script in a scratch directory, avoiding
        # its fixed a.out/tmp.o/tmp.out names in the user's repository.
        d = out/'official-default'; d.mkdir()
        for name in ('bin','lib','testcase','optimize_test.py'):
            (d/name).symlink_to(root/name)
        (d/'test_output').mkdir()
        p = run([sys.executable,'optimize_test.py'],'official_default',cwd=d,timeout=180)
        text = p.stdout.decode(errors='replace')
        require(text.count('Correct Answer on') == 5 and text.count('Optimize Test Passed on') == 4,
                'Expected 5 semantic and 4 optimization checks; see official_default.log')
        require(not re.search(r'Wrong Answer|Error on|Failed on|Time Limit',text),'Official default failure; see official_default.log')
        print('  Default official: 5/5 semantic, 4/4 optimization', flush=True)
    check('official default', official_default)
    objects = sorted(p for p in (root/'obj').rglob('*.o') if p != root/'obj/main.o')
    for index,(src, expected) in enumerate(UNIT,1):
        def unit(src=src, expected=expected, index=index):
            exe = out/f'unit{index}'
            require(bool(objects),'No object files; rebuild required')
            run(['g++','-std=c++17','-DLOCAL_TEST','-I.','-Iinterfaces','-Iutils',suite/src,*objects,'-o',exe],f'unit{index}_compile',timeout=180)
            p = run([exe],f'unit{index}_run')
            require(expected in p.stdout.decode(errors='replace'),f'Expected {expected}; see unit{index}_run.log')
        check('unit '+src, unit)
    for src, expected in END_TO_END:
        def e2e(src=src, expected=expected):
            p = run([sys.executable,suite/src], 'e2e_'+Path(src).stem,timeout=600)
            text = p.stdout.decode(errors='replace')
            print(text.rstrip(),flush=True)
            require(expected in text,f'Missing success marker: {expected}')
        check('end-to-end '+src, e2e)

    def counts(ir):
        return [len(ir.splitlines()), *[len(re.findall(p,ir,re.M)) for p in (r'^\s*%[^\n]*=\s*alloca\b',r'^\s*%[^\n]*=\s*load\b',r'^\s*store\b',r'^\s*br\s+i1\b',r'^\s*(?:%[^\n]*=\s*)?call\b')]]

    def same_answer(data, expected, stem):
        actual = out/(stem+'.actual')
        answer = out/(stem+'.expected')
        actual.parent.mkdir(parents=True,exist_ok=True)
        actual.write_bytes(data); answer.write_bytes(expected)
        run(['diff','--strip-trailing-cr','-b','-q',actual,answer],stem+'_diff')

    def ir_body(ir, fn):
        m=re.search(r'^\s*define\b[^\n]*@'+re.escape(fn)+r'\s*\([^\n]*\)\s*\{(.*?)^\s*\}',ir,re.M|re.S)
        require(m is not None,f'Function {fn} absent')
        return m.group(1)

    def case(src, expected, stdin, group, label, effect=None):
        result = {}
        irs = {}
        errors = []
        for mode in ('O0','O1'):
            stem = f'cases/{group}/{label}/{mode}'
            ll = out/(stem+'.ll'); ll.parent.mkdir(parents=True,exist_ok=True)
            exe = out/(stem+'.exe')
            row = [group,label,mode,'FAIL','','','','','','']
            try:
                run([compiler,'-llvm','-o',ll,'-'+mode,src],stem+'_compile',timeout=60)
                ir = ll.read_text(); irs[mode]=ir
                row[4:] = counts(ir)
                if verifier:
                    run([verifier,'-passes=verify','-disable-output',ll],stem+'_verify')
                run(['clang-15','-O0','-static','-w',ll,lib,'-o',exe],stem+'_link',timeout=90)
                p = run([exe],stem+'_run',stdin=stdin,timeout=args.run_timeout,allow_exit=True)
                data=p.stdout
                if data and not data.endswith(b'\n'): data+=b'\n'
                data+=str(p.returncode).encode()+b'\n'
                same_answer(data,expected,stem)
                result[mode]=(p.stdout,p.returncode)
                row[3]='PASS'
            except Exception as exc:
                errors.append(f'{mode}: {exc}')
            finally:
                stats.append(row)
                # Retain IR and logs; remove large binaries.
                exe.unlink(missing_ok=True)
        if errors:
            raise RuntimeError('; '.join(errors))
        require(result['O0']==result['O1'],'O0 and O1 stdout/exit status differ')
        if effect == 'gvn':
            body0,body1 = (ir_body(irs[m],'f') for m in ('O0','O1'))
            a,b=(len(re.findall(r'\badd i32\b',x)) for x in (body0,body1))
            require(a>=2 and b==1,f'GVN/CSE expected >=2 -> 1 adds; got {a} -> {b}')
            print(f'  GVN/CSE add count: {a} -> {b}',flush=True)
        if effect == 'gcm':
            body = ir_body(irs['O1'],'f')
            blocks=re.split(r'(?m)^\s*(?:Block\d+|[A-Za-z_][\w.]*|\d+):[^\n]*\n',body)
            blocks=[x for x in blocks if x.strip()]
            require(bool(blocks) and len(re.findall(r'\bmul i32\b',body))==1 and re.search(r'\bmul i32\b',blocks[0]),'GCM expected sole mul in entry block; inspect O1.ll')
            print('  GCM: invariant mul placed in entry block',flush=True)

    def official_cases(group, paths, expected_count):
        good=0
        require(len(paths)==expected_count,f'Expected {expected_count} cases, found {len(paths)}')
        for src in paths:
            label=str(src.relative_to(root/'testcase'/group)).replace('/','__').removesuffix('.sy')
            def one(src=src,label=label):
                inp=src.with_suffix('.in')
                case(src,src.with_suffix('.out').read_bytes(),inp.read_bytes() if inp.exists() else b'',group,label)
            good+=check(group+' '+label,one)
        print(f'{group} semantic (both modes): {good}/{len(paths)} PASS',flush=True)

    opt_paths=sorted(p for p in suite.rglob('*.sy') if p.parent.name in ('basic_mem2reg','mem2reg','eliUnreachablebb','sccp','scalar_cse','adce','scalar_licm'))
    check('official optimization corpus',lambda:official_cases('optimize',opt_paths,11))
    extra=out/'extra_sources'; extra.mkdir()
    for label,source,expected in EXTRA:
        src=extra/(label+'.sy'); src.write_text(source)
        check('extra '+label,lambda src=src,label=label,expected=expected:case(src,expected.encode(),b'','extra',label,label if label in ('gvn','gcm') else None))
    paths=sorted((root/'testcase/functional').rglob('*.sy'))
    check('functional corpus',lambda:official_cases('functional',paths,200))
    with (out/'ir_stats.csv').open('w',newline='') as f:
        w=csv.writer(f);w.writerow(['suite','case','mode','status','lines','alloca','load','store','conditional_br','call']);w.writerows(stats)
    with (out/'summary.txt').open('w') as f:
        for name,status in checks: f.write(f'{status} {name}\n')
        for name,msg in failures: f.write(f'FAIL DETAIL {name}: {msg}\n')
        f.write(f'FINAL: {"FAIL" if failures else "PASS"}; {len(failures)} failed checks\n')
    print(f'FINAL: {"FAIL" if failures else "PASS"}; {len(failures)} failed checks',flush=True)
    print(f'Summary: {out}/summary.txt\nIR statistics: {out}/ir_stats.csv',flush=True)
    for name,msg in failures: print(f'FAIL DETAIL {name}: {msg}',flush=True)
    return int(bool(failures))


if __name__=='__main__':
    sys.exit(main())
