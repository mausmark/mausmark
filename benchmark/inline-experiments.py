"""Isolated inline-parser experiments; never modifies shipping source.

Run from repository root: python3 benchmark/inline-experiments.py baseline
Artifacts: .benchmark-cache/profiles/inline-20261026/<variant>/
All compilation is sequential. Generated snapshots retain exact parser inputs.
"""
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path.cwd()
OUT = Path(os.environ.get('INLINE_EXPERIMENT_DIR', ROOT / '.benchmark-cache/profiles/inline-20261026')).resolve()


def run(args, cwd=ROOT, **kwargs):
    display = args[:2] + ['<inline compiler recipe>'] if len(args) > 2 and args[1] == '-c' and len(str(args[2])) > 200 else args
    print('+', ' '.join(map(str, display)), file=sys.stderr, flush=True)
    return subprocess.run(list(map(str, args)), cwd=cwd, check=True, **kwargs)


def replace(s, old, new):
    assert s.count(old) == 1, (old[:100], s.count(old))
    return s.replace(old, new)


def snapshot(name):
    dest = OUT / name
    if dest.exists():
        raise RuntimeError(f'{dest} exists; use a fresh name rather than overwrite evidence')
    dest.mkdir(parents=True)
    for sub in ['src', 'test', 'tools', 'js', 'web']:
        shutil.copytree(ROOT / sub, dest / sub)
    shutil.copy2(ROOT / 'build.sh', dest / 'build.sh')
    for file in ['package.json', 'reference-matching.js']:
        shutil.copy2(ROOT / file, dest / file)
    (dest / 'README.md').write_text('Isolated performance snapshot.\n')
    return dest


def build(dest):
    run(['clang', '-O2', '-ffreestanding', '-Isrc', 'test/bench_ast_batch.c', '-o', 'native'], dest)
    run(['sh', '-c', '. ./tools/build-wasm.sh; compile_wasm core.wasm -Os on -msimd128 -DMAUSMARK_AST_ONLY'], dest)
    run(['clang', '-O2', '-ffreestanding', '-Isrc', '-S', 'test/bench_ast_batch.c', '-o', 'native.s'], dest)
    with (dest / 'sizes.txt').open('w') as f:
        run(['size', 'native'], dest, stdout=f)
        f.write(f'WASM bytes: {(dest / "core.wasm").stat().st_size}\n')
    (dest / 'metadata.json').write_text(json.dumps({
        'parserSha256': hashlib.sha256((dest / 'src/parser.c').read_bytes()).hexdigest(),
        'nativeSha256': hashlib.sha256((dest / 'native').read_bytes()).hexdigest(),
        'wasmSha256': hashlib.sha256((dest / 'core.wasm').read_bytes()).hexdigest(),
    }, indent=2) + '\n')


def candidates(s, name):
    header = (ROOT / 'benchmark/inline-candidates.h').read_text()
    lut = []
    for c in range(256):
        punct = 33 <= c <= 47 or 58 <= c <= 64 or 91 <= c <= 96 or 123 <= c <= 126
        mdsp = c in [0, 9, 10, 11, 12, 13, 32]
        cmsp = c in [0, 9, 10, 12, 13, 32]
        lut.append(int(mdsp) | int(cmsp) * 2 | int(punct) * 4 | int(c != 0 and c < 128 and not mdsp and not punct) * 8)
    header += '\nstatic const u8 exp_lut[256] = {' + ','.join(map(str, lut)) + '};\n'
    # Class 0 ordinary, 1 whitespace, 2 punctuation; separate star/underscore.
    pair = []
    for underscore in [False, True]:
        for before in range(3):
            for after in range(3):
                left = after != 1 and (after != 2 or before in [1, 2])
                right = before != 1 and (before != 2 or after in [1, 2])
                op = left and (not underscore or not right or before == 2)
                cl = right and (not underscore or not left or after == 2)
                pair.append(int(op) | int(cl) * 2)
    header += '\nstatic const u8 exp_pair[18] = {' + ','.join(map(str, pair)) + '};\n'
    s = replace(s, '// ASCII punctuation — flanking neighbour class.', header + '\n// ASCII punctuation — flanking neighbour class.')
    if name in ['range', 'bitset', 'lut']:
        fn = {'range': 'exp_range', 'bitset': 'exp_bitset', 'lut': None}[name]
        expr = lambda x: f'{fn}((u8){x})' if fn else f'exp_lut[{x}]'
        for var, cp in [('n', 'after'), ('p', 'before')]:
            s = replace(s, f'b32 {var}sp = {cp} == 0 || cm_flank_space({cp});',
                        f'b32 {var}sp = {cp} < 128 ? ({expr(cp)} & 2) != 0 : cm_flank_space({cp});')
            s = replace(s, f'b32 {var}pu = !{var}sp && cm_flank_punct({cp});',
                        f'b32 {var}pu = !{var}sp && ({cp} < 128 ? ({expr(cp)} & 4) != 0 : cm_flank_punct({cp}));')
    elif name == 'legacy-lut':
        s = replace(s, 'can_open = next != 0 && !char_is_space(next);', 'can_open = !(exp_lut[next] & 1);')
        s = replace(s, 'can_close = prev != 0 && !char_is_space(prev);', 'can_close = !(exp_lut[prev] & 1);')
        s = replace(s, 'word_open = can_open && is_word_char(prev);', 'word_open = can_open && (exp_lut[prev] & 8);')
        s = replace(s, 'word_close = can_close && is_word_char(next);', 'word_close = can_close && (exp_lut[next] & 8);')
    elif name == 'pair':
        start = s.index('                b32 left = !nsp')
        end = s.index('                // TOKF_WORD_*', start)
        s = s[:start] + '''                u8 pc = psp ? 1 : ppu ? 2 : 0;
                u8 nc = nsp ? 1 : npu ? 2 : 0;
                u8 flags = exp_pair[(ch == '_' ? 9 : 0) + pc * 3 + nc];
                can_open = flags & 1;
                can_close = flags & 2;
''' + s[end:]
    elif name.startswith('run-'):
        fn = 'exp_run_' + name[4:]
        for ch in ["'`'", 'ch']:
            s = replace(s, f'isize j = p + 1;\n            while (j < hi && d[j] == {ch}) j += 1;', f'isize j = {fn}(d, p, hi, {ch});')
    elif name != 'helpers':
        raise RuntimeError('unknown variant: ' + name)
    return s


def diagnostics(s):
    header = (ROOT / 'benchmark/inline-diagnostics.h').read_text()
    s = replace(s, '// ASCII punctuation — flanking neighbour class.', header + '\n// ASCII punctuation — flanking neighbour class.')
    s = replace(s, "while (j < hi && d[j] == '`') j += 1;", "while (j < hi && d[j] == '`') j += 1;\n            exp_diag_run('`', j-p, p > 0 ? d[p-1] : 0, j < n ? d[j] : 0);")
    s = replace(s, 'u8 next = j < n ? d[j] : 0;', 'exp_diag_run(ch, j-p, prev, j < n ? d[j] : 0);\n            u8 next = j < n ? d[j] : 0;')
    # Rejection cursor for every return in each grammar. Explicit lists make
    # source drift fail closed instead of silently collecting the wrong position.
    for func, endmark, cm, cursors in [
        ('scan_angle_cm', "// A '<'-initiated span", 1,
         ['le', 'le', 'le', 'le', 'i+2', 'le', 'le', 'le', 't', 'le', 't', 'le', 'le', 't+1', 't', 'le', 'le', 'le', 'v']),
        ('scan_angle', '// One indent unit', 0, ['t', 'le', 'e', 'le']),
    ]:
        start = s.index('static isize ' + func + '(')
        end = s.index(endmark, start)
        body = s[start:end]
        index = 0
        def ret(m):
            nonlocal index
            value = m.group(1)
            if value == 'scan_angle_cm(d, i, le, kind)':
                return m.group(0)  # CM records itself, do not double count
            if value in ['0', '-1']:
                assert index < len(cursors), (func, index)
                pos = cursors[index]
                index += 1
            else:
                pos = 'i'
            return f'return exp_diag_angle(({value}), i, le, {pos}, __LINE__, {cm}, *kind);'
        body = re.sub(r'return ([^;]+);', ret, body)
        body = re.sub(r'find_any4\(([^)]+)\)', lambda m: 'exp_diag_find(' + m.group(1) + f', {cm})', body)
        assert index == len(cursors), (func, index, len(cursors))
        s = s[:start] + body + s[end:]
    return s


def wasm_sections(path):
    data = path.read_bytes()
    assert data[:8] == b'\0asm\1\0\0\0'
    pos, result = 8, []
    while pos < len(data):
        section = data[pos]
        pos += 1
        length, shift = 0, 0
        while True:
            b = data[pos]
            pos += 1
            length |= (b & 127) << shift
            if not b & 128:
                break
            shift += 7
        if section:  # Only custom/name sections may differ in inspection builds.
            result.append((section, data[pos:pos+length]))
        pos += length
    return result


def inspect(names):
    objdump = os.environ.get('LLVM_OBJDUMP') or shutil.which('llvm-objdump') or '/opt/homebrew/opt/llvm/bin/llvm-objdump'
    for name in names:
        dest = OUT / name
        recipe = (dest / 'tools/build-wasm.sh').read_text().replace('-Wl,--strip-all', '')
        run(['sh', '-c', recipe + '\ncompile_wasm core-names.wasm -Os on -msimd128 -DMAUSMARK_AST_ONLY'], dest)
        assert wasm_sections(dest / 'core.wasm') == wasm_sections(dest / 'core-names.wasm'), name
        with (dest / 'wasm.s').open('w') as f:
            run([objdump, '-d', 'core-names.wasm'], dest, stdout=f)
        with (dest / 'native-symbols.txt').open('w') as f:
            run(['nm', '-nm', 'native'], dest, stdout=f)


def check(names):
    for name in names:
        dest = OUT / name
        # Actual candidate lexer flags as well as independent helper functions.
        run(['clang', '-O2', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
             '-I' + str(dest / 'src'), ROOT / 'benchmark/inline-helper-check.c', '-o', dest / 'helper-check'])
        with (dest / 'helper-check.log').open('w') as f:
            run([dest / 'helper-check'], stdout=f, stderr=subprocess.STDOUT)
        with (dest / 'parser-check.log').open('w') as f:
            run(['sh', './build.sh', 'test', '--sanitize', '--strict'], dest, stdout=f, stderr=subprocess.STDOUT)


def layouts(names):
    for name in ['baseline'] + names:
        dest = OUT / name
        for suffix, flag in [('align64', '-falign-functions=64'),
                             ('block16', '-mllvm=-align-all-nofallthru-blocks=4')]:
            run(['clang', '-O2', '-ffreestanding', '-Isrc', flag,
                 'test/bench_ast_batch.c', '-o', 'native-' + suffix], dest)


def gates(names):
    for name in names:
        dest = OUT / name
        # Earlier snapshots predate adding these JS consumer dependencies.
        for file in ['package.json', 'reference-matching.js']:
            if not (dest / file).exists():
                shutil.copy2(ROOT / file, dest / file)
        for gate in ['spec', 'golden', 'wasm-check']:
            with (dest / f'gate-{gate}.log').open('w') as f:
                run(['sh', './build.sh', gate, '--strict'], dest, stdout=f, stderr=subprocess.STDOUT)


def hashes(names):
    workloads = ['grubs.text', 'test/cases/mobydick.md', 'test/cases/mobydick-hard.md',
                 '--list=.benchmark-cache/corpora/curl/files.txt', '--list=.benchmark-cache/corpora/tldr/files.txt']
    expected, results = {}, []
    for name in ['baseline'] + names:
        print('native corpus hashes:', name, file=sys.stderr, flush=True)
        for workload in workloads:
            for cm in [False, True]:
                args = [str(OUT / name / 'native'), '--hash'] + (['--cm'] if cm else []) + [workload]
                p = subprocess.run(args, check=True, capture_output=True, text=True)
                key = (workload, cm)
                if name == 'baseline':
                    expected[key] = p.stdout.strip()
                assert p.stdout.strip() == expected[key], (name, workload, cm)
                results.append(dict(variant=name, workload=workload, dialect='cm' if cm else 'md', astHash=p.stdout.strip()))
    (OUT / 'native-corpus-hashes.json').write_text(json.dumps(results, indent=2) + '\n')


if __name__ == '__main__':
    name = sys.argv[1]
    if name == 'inspect':
        inspect(sys.argv[2:])
        sys.exit(0)
    if name == 'check':
        check(sys.argv[2:])
        sys.exit(0)
    if name == 'layouts':
        layouts(sys.argv[2:])
        sys.exit(0)
    if name == 'gates':
        gates(sys.argv[2:])
        sys.exit(0)
    if name == 'hashes':
        hashes(sys.argv[2:])
        sys.exit(0)
    dest = snapshot(name)
    if name.startswith('diagnostics'):
        parser = dest / 'src/parser.c'
        parser.write_text(diagnostics(parser.read_text()))
        bench = dest / 'test/bench_ast_batch.c'
        bench.write_text(replace(bench.read_text(), 'int main(int argc, char **argv) {', 'int main(int argc, char **argv) {\n    atexit(exp_diag_dump);'))
        run(['clang', '-O2', '-ffreestanding', '-Isrc', 'test/bench_ast_batch.c', '-o', 'diagnostics'], dest)
        rows = []
        workloads = [('grubs', ['grubs.text']), ('mobydick', ['test/cases/mobydick.md']), ('mobydick-hard', ['test/cases/mobydick-hard.md'])] + [(n, [f'--list=.benchmark-cache/corpora/{n}/files.txt']) for n in ['curl', 'tldr']]
        for workload, args in workloads:
            for cm in [False, True]:
                p = run([dest / 'diagnostics', '--hash'] + (['--cm'] if cm else []) + args, capture_output=True, text=True)
                rows.append(dict(name=workload, dialect='cm' if cm else 'md', hash=p.stdout.strip(), csv=p.stderr.splitlines()))
        (dest / 'diagnostics.json').write_text(json.dumps(rows, indent=2) + '\n')
        sys.exit(0)
    if name != 'baseline':
        parser = dest / 'src/parser.c'
        parser.write_text(candidates(parser.read_text(), name))
    build(dest)
    if name == 'baseline':
        run(['clang', '-O2', '-g', '-fno-omit-frame-pointer', '-ffreestanding', '-Isrc', 'test/bench_ast_batch.c', '-o', 'profile'], dest)
