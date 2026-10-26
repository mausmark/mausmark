"""Isolated refinements and real-shape comparisons. Never edits shipping source.

Use a fresh INLINE_FOLLOWUP_DIR to rebuild. Frozen original snapshots are selected
by INLINE_BASELINE_DIR. Measurements are sequential and outputs never overwritten.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import statistics
import struct
import subprocess
import sys

ROOT = Path.cwd()
BASE = Path(os.environ.get('INLINE_BASELINE_DIR', ROOT / '.benchmark-cache/profiles/inline-20261026')).resolve()
OUT = Path(os.environ.get('INLINE_FOLLOWUP_DIR', ROOT / '.benchmark-cache/profiles/inline-followup-20261026')).resolve()
spec = importlib.util.spec_from_file_location('inline_experiments', ROOT / 'benchmark/inline-experiments.py')
exp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(exp)
ORIGINALS = ['range', 'bitset', 'lut', 'pair', 'legacy-lut', 'run-short', 'run-wide', 'run-hybrid']
REFINED = ['range-once', 'bitset-once', 'lut-once', 'pair-linear', 'legacy-mask',
           'run-peel1', 'hybrid-cold', 'range-split', 'bitset-split', 'lut-split',
           'lut-unified']


def run(args, **kwargs):
    print('+', ' '.join(map(str, args)), file=sys.stderr, flush=True)
    return subprocess.run(list(map(str, args)), check=True, **kwargs)


def source(name):
    baseline = (BASE / 'baseline/src/parser.c').read_text()
    if name in ORIGINALS or name == 'helpers':
        return exp.candidates(baseline, name)
    s = exp.candidates(baseline, 'helpers')
    if name == 'lut-unified':
        s = source('lut-once')
        start = s.index('            if (!dl->flanking_cm) {')
        end = s.index('            if (can_open || can_close) {', start)
        s = s[:start] + '''            u8 pbyte = exp_lut[prev], nbyte = exp_lut[next];
            if (!dl->flanking_cm) {
                // Markdown.pl's byte classes; exp_lut's Markdown bit also marks
                // NUL, preserving the explicit start/end-of-line exclusions.
                can_open = (nbyte & 1) == 0;
                can_close = (pbyte & 1) == 0;
                word_open = can_open && (pbyte & 8) != 0;
                word_close = can_close && (nbyte & 8) != 0;
            } else {
                // CommonMark's left/right-flanking rules. Reuse the byte class
                // for ASCII and fall back to the codepoint class only for a
                // non-ASCII neighbour. Start/end of line count as whitespace.
                u32 before = prev < 0x80 ? prev : cm_flank_before(input, p);
                u32 after = next < 0x80 ? next : cm_flank_after(input, j);
                u8 pb = prev < 0x80 ? pbyte : exp_class_once(before);
                u8 nb = next < 0x80 ? nbyte : exp_class_once(after);
                b32 nsp = (nb & 2) != 0, psp = (pb & 2) != 0;
                b32 npu = (nb & 4) != 0, ppu = (pb & 4) != 0;
                b32 left = !nsp && (!npu || psp || ppu);
                b32 right = !psp && (!ppu || nsp || npu);
                if (ch == '_') {
                    // '_' additionally may not open or close intraword, which is
                    // the rule that keeps snake_case identifiers intact.
                    can_open = left && (!right || ppu);
                    can_close = right && (!left || npu);
                } else {
                    can_open = left;
                    can_close = right;
                }
                // TOKF_WORD_* drives the Markdown-only intraword scoping bound
                // in resolve_tokens. CommonMark has no such rule -- flanking
                // already decided everything -- so leaving these clear makes
                // both guards there no-ops and the resolver needs no change.
                word_open = word_close = 0;
            }
''' + s[end:]
    elif name == 'ascii-guard':
        start = s.index('                u32 before = prev < 0x80 ? prev : cm_flank_before(input, p);')
        end = s.index('                // TOKF_WORD_*', start)
        body = s[start:end]
        ascii_body = body.replace('u32 before = prev < 0x80 ? prev : cm_flank_before(input, p);', 'u32 before = prev;')
        ascii_body = ascii_body.replace('u32 after = next < 0x80 ? next : cm_flank_after(input, j);', 'u32 after = next;')
        # Keep predicates and flanking identical. The only experiment is making
        # the no-Unicode-call path explicit before any cold-call save context.
        s = s[:start] + '                if ((prev | next) < 128) {\n' + ascii_body + '                } else {\n' + body + '                }\n' + s[end:]
    elif name == 'lut-flag-call':
        # Isolate the complete CM decision so its live temporaries cannot
        # interfere with the untouched legacy arm's register allocation.
        # This trades one CM-only direct call for the scanner's current spills;
        # it is an experiment, not an assertion that call overhead is cheaper.
        s = source('lut-once')
        start = s.index('                u32 before = prev < 0x80 ? prev : cm_flank_before(input, p);')
        end = s.index('                // TOKF_WORD_*', start)
        body = s[start:end]
        helper = '''static __attribute__((noinline)) u8 exp_cm_flags(String input, isize p, isize j, u8 prev, u8 next, u8 ch) {
    b32 can_open, can_close;
''' + body + '''    return (u8)(can_open | (can_close << 1));
}
'''
        s = s[:start] + '''                u8 flags = exp_cm_flags(input, p, j, prev, next, ch);
                can_open = flags & 1;
                can_close = flags & 2;
''' + s[end:]
        at = s.rindex('static isize scan_inline(String input,')
        s = s[:at] + helper + s[at:]
    elif name.endswith(('-once', '-split')):
        kind = name.split('-')[0]
        expr = f'exp_{kind}((u8)c)' if kind != 'lut' else 'exp_lut[c]'
        if name.endswith('-split'):
            helper = f'''static __attribute__((noinline)) u8 exp_class_unicode(u32 c) {{
    if (cm_flank_space(c)) return 2;
    return cm_flank_punct(c) ? 4 : 0;
}}
static __attribute__((always_inline)) inline u8 exp_class_once(u32 c) {{
    if (c < 128) return {expr};
    return exp_class_unicode(c);
}}
'''
        else:
            helper = f'''static inline u8 exp_class_once(u32 c) {{
    if (c < 128) return {expr};
    if (cm_flank_space(c)) return 2;
    return cm_flank_punct(c) ? 4 : 0;
}}
'''
        at = s.rindex('static isize scan_inline(String input,')
        s = s[:at] + helper + s[at:]
        s = exp.replace(s, '''                b32 nsp = after == 0 || cm_flank_space(after);
                b32 psp = before == 0 || cm_flank_space(before);
                b32 npu = !nsp && cm_flank_punct(after);
                b32 ppu = !psp && cm_flank_punct(before);''', '''                u8 pb = exp_class_once(before), nb = exp_class_once(after);
                b32 nsp = (nb & 2) != 0, psp = (pb & 2) != 0;
                b32 npu = (nb & 4) != 0, ppu = (pb & 4) != 0;''')
    elif name == 'legacy-mask':
        s = exp.candidates(baseline, 'legacy-lut')
        for dst, can, other in [('open', 'open', 'prev'), ('close', 'close', 'next')]:
            s = exp.replace(s, f'word_{dst} = can_{can} && (exp_lut[{other}] & 8);',
                            f'word_{dst} = can_{can} & (exp_lut[{other}] >> 3);')
    elif name == 'pair-linear':
        s = exp.candidates(baseline, 'pair')
        s = exp.replace(s, 'u8 pc = psp ? 1 : ppu ? 2 : 0;', 'u8 pc = (u8)(psp + ppu * 2);')
        s = exp.replace(s, 'u8 nc = nsp ? 1 : npu ? 2 : 0;', 'u8 nc = (u8)(nsp + npu * 2);')
    elif name == 'run-peel1':
        helper = '''#define EXP_HAS_PEEL1 1
static inline isize exp_run_peel1(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    if (j == hi || d[j] != c) return j;
    ++j;
    while (j < hi && d[j] == c) ++j;
    return j;
}
'''
        s = exp.replace(s, '// ASCII punctuation — flanking neighbour class.', helper + '// ASCII punctuation — flanking neighbour class.')
        for ch in ["'`'", 'ch']:
            s = exp.replace(s, f'isize j = p + 1;\n            while (j < hi && d[j] == {ch}) j += 1;',
                            f'isize j = exp_run_peel1(d, p, hi, {ch});')
    elif name == 'hybrid-cold':
        s = exp.candidates(baseline, 'run-hybrid')
        s = exp.replace(s, 'static inline isize exp_run_hybrid(', '''static __attribute__((noinline)) isize exp_run_cold(const u8 *d, isize p, isize hi, u8 c) {
    return exp_run_wide(d, p, hi, c);
}
static inline isize exp_run_hybrid(''')
        s = exp.replace(s, 'return exp_run_wide(d, j, hi, c);', 'return exp_run_cold(d, j, hi, c);')
    else:
        raise ValueError(name)
    return s


def refine(names):
    assert_source()
    exp.OUT = OUT
    for name in names or REFINED:
        dest = exp.snapshot(name)
        (dest / 'src/parser.c').write_text(source(name))
        exp.build(dest)


def source_check():
    for name in REFINED:
        actual = (OUT / name / 'src/parser.c').read_text()
        assert source(name) == actual, name
    print(f'All {len(REFINED)} refinement recipes exactly reproduce frozen parser sources.')


def assert_source():
    # snapshot() copies the working tree: never mix a frozen parser with a newer
    # foundation/ABI/build recipe and describe it as the same baseline.
    for folder in ['src', 'tools']:
        for p in (BASE / 'baseline' / folder).rglob('*'):
            if p.is_file():
                local = ROOT / p.relative_to(BASE / 'baseline')
                assert local.is_file() and p.read_bytes() == local.read_bytes(), str(local)


def prepare():
    assert_source()
    OUT.mkdir(parents=True, exist_ok=True)
    exp.OUT = OUT
    dest = exp.snapshot('trace')
    s = (BASE / 'baseline/src/parser.c').read_text()
    at = s.rindex('static isize scan_inline(String input,')
    s = s[:at] + (ROOT / 'benchmark/inline-trace.h').read_text() + '\n' + s[at:]
    for ch in ["'`'", 'ch']:
        old = f'while (j < hi && d[j] == {ch}) j += 1;'
        s = exp.replace(s, old, old + f'\n            exp_trace(input, p, j, hi, {ch}, dl->flanking_cm);')
    (dest / 'src/parser.c').write_text(s)
    bench = (BASE / 'baseline/test/bench_ast_batch.c').read_text()
    bench = exp.replace(bench, '        MmDoc *d = mm_parse(', '        exp_trace_doc = (u32)j;\n        MmDoc *d = mm_parse(')
    (dest / 'test/bench_ast_batch.c').write_text(bench)
    run(['clang', '-O2', '-ffreestanding', '-Isrc', 'test/bench_ast_batch.c', '-o', 'trace'], cwd=dest)
    workloads = [('article', 'grubs.text'), ('book', 'test/cases/mobydick.md'), ('wrapped', 'test/cases/mobydick-hard.md'),
                 ('curl', '--list=.benchmark-cache/corpora/curl/files.txt'), ('tldr', '--list=.benchmark-cache/corpora/tldr/files.txt')]
    rows = []
    for name, arg in workloads:
        for cm in [0, 1]:
            path = OUT / f'{name}-{"cm" if cm else "md"}.trace'
            path.touch(exist_ok=False)  # Empty wrapped traces still have a file.
            args = ['--hash', *(['--cm'] if cm else []), arg]
            p = run([dest / 'trace', *args], env={**os.environ, 'INLINE_TRACE': str(path)}, capture_output=True, text=True)
            b = run([BASE / 'baseline/native', *args], capture_output=True, text=True)
            assert p.stdout == b.stdout, (name, cm)
            rows.append(dict(name=name, cm=cm, hash=p.stdout, events=path.stat().st_size // 128))
            if name in ['curl', 'tldr']:
                files = (ROOT / f'.benchmark-cache/corpora/{name}/files.txt').read_text().splitlines()
                counts = [0] * len(files)
                raw = path.read_bytes()
                for offset in range(0, len(raw), 128):
                    event = struct.unpack_from('<8I', raw, offset)
                    if name == 'tldr' or event[3] != 96:
                        counts[event[7]] += 1
                minimum, limit = (10, 40) if name == 'curl' else (4, 128)
                eligible = [i for i, n in enumerate(counts) if n >= minimum]
                eligible.sort(key=lambda i: (-counts[i] / Path(files[i]).stat().st_size, i))
                prefix = f'{name}-{"cm" if cm else "md"}'
                (OUT / (prefix + '-active.files')).write_text(''.join(files[i] + '\n' for i in eligible[:limit]))
                (OUT / (prefix + '-inert.files')).write_text(''.join(file + '\n' for i, file in enumerate(files) if not counts[i]))
    (OUT / 'traces.json').write_text(json.dumps(rows, indent=2))


def directory(name):
    return (BASE if name in ORIGINALS + ['baseline'] else OUT) / name


def shape_build():
    for name in ['baseline'] + ORIGINALS + REFINED:
        dest = directory(name)
        if (dest / 'native-shape').exists(): raise RuntimeError(f'{dest}/native-shape exists')
        s = (dest / 'test/bench_ast_batch.c').read_text()
        # Exact timing loop stays unchanged; only skip its unrelated memcpy test.
        needle = '    double cp = measure('
        s = exp.replace(s, needle, '    if (getenv("INLINE_AST_ONLY")) return 0;\n' + needle)
        (dest / 'test/shape.c').write_text(s)
        run(['clang', '-O2', '-ffreestanding', '-Isrc', 'test/shape.c', '-o', 'native-shape'], cwd=dest)


def placements(hold):
    names = ['baseline', 'lut', 'lut-once', 'run-hybrid', 'hybrid-cold']
    for name in names:
        src = directory(name)
        if hold:
            dest = OUT / ('hold-' + name)
            shutil.copytree(src, dest)
            parser = dest / 'src/parser.c'
            s = parser.read_text()
            needle = 'static void resolve_tokens('
            # Both declaration and definition must agree on alignment.
            assert needle in s
            s = s.replace(needle, 'static __attribute__((aligned(4096))) void resolve_tokens(')
            parser.write_text(s)
            run(['clang', '-O2', '-ffreestanding', '-Isrc', 'test/shape.c', '-o', 'native'], cwd=dest)
        else:
            dest = src
            for n in [0, 8, 16, 24]:
                s = f'__attribute__((used,noinline)) void exp_padding(void) {{ __asm__ __volatile__(".rept {n}\\n nop\\n .endr"); }}\n'
                s += (dest / 'test/shape.c').read_text()
                path = dest / f'test/pad-{n}.c'
                if path.exists() or (dest / f'native-pad-{n}').exists(): raise RuntimeError(f'padding evidence exists: {dest}, {n}')
                path.write_text(s)
                run(['clang', '-O2', '-ffreestanding', '-Isrc', path.relative_to(dest), '-o', f'native-pad-{n}'], cwd=dest)


def shapes(mode='plain'):
    output = OUT / {'plain': 'shapes-native.json', 'pads': 'shapes-pads.json', 'hold': 'shapes-hold.json'}[mode]
    with output.open('x') as out:
        rows = []
        names = ORIGINALS + REFINED if mode == 'plain' else ['lut', 'lut-once', 'run-hybrid', 'hybrid-cold']
        for pass_id in range(3):
            for name in names:
                runs = name.startswith('run-') or name == 'hybrid-cold'
                cm = int(name != 'legacy-lut' and name != 'legacy-mask')
                corpus = 'tldr' if runs else 'curl'
                selected = OUT / f'{corpus}-{"cm" if cm else "md"}-active.files'
                cases = [('active', cm, '--list=' + str(selected)),
                         ('inert', 1, '--list=' + str(OUT / 'tldr-cm-inert.files')) if runs else ('other-dialect', 1-cm, '--list=' + str(selected)),
                         ('wrapped', cm, 'test/cases/mobydick-hard.md')]
                for pad in ([0, 8, 16, 24] if mode == 'pads' else [None]):
                    for shape, dialect, arg in cases:
                        roots = [directory('baseline'), directory(name)]
                        if mode == 'hold': roots = [OUT / 'hold-baseline', OUT / ('hold-' + name)]
                        binary_name = 'native' if mode == 'hold' else f'native-pad-{pad}' if pad is not None else 'native-shape'
                        binaries = [root / binary_name for root in roots]
                        args = [*(['--cm'] if dialect else []), arg]
                        hashes = [run([b, '--hash', *args], capture_output=True, text=True).stdout for b in binaries]
                        assert hashes[0] == hashes[1]
                        values = [None, None]
                        for v in ([1, 0] if pass_id % 2 else [0, 1]):
                            p = run([binaries[v], '--samples', *args], env={**os.environ, 'INLINE_AST_ONLY': '1'}, capture_output=True, text=True)
                            line = p.stdout.split('AST samples (us/doc):')[1].splitlines()[0]
                            samples = list(map(float, line.split()))
                            values[v] = dict(samples=samples, median=statistics.median(samples), output=p.stdout)
                        rows.append(dict(variant=name, pass_id=pass_id, shape=shape, cm=dialect, pad=pad, hash=hashes[0], values=values,
                                         gain=(values[0]['median']/values[1]['median']-1)*100))
            out.seek(0); json.dump(rows, out, indent=2); out.truncate(); out.flush()


def compare(engine, passes, names):
    label = os.environ.get('INLINE_RUN_LABEL', '')
    if label and not label.replace('-', '').replace('_', '').isalnum(): raise ValueError('invalid run label')
    output = OUT / f'confirmation-{engine}-{passes}{"-" + label if label else ""}.json'
    if output.exists(): raise RuntimeError('confirmation exists')
    partial = output.with_suffix('.partial.json')
    with partial.open('x') as out:
        results = []
        for name in names:
            env = {**os.environ, 'PERF_PASSES': str(passes), 'WASM_BENCH_WARM_MS': os.environ.get('WASM_BENCH_WARM_MS', '2000')}
            if engine == 'native':
                command = ['node', 'benchmark/compare-native.mjs', BASE / 'baseline/native', directory(name) / 'native']
            else:
                command = [engine, 'benchmark/compare-wasm.mjs', BASE / 'baseline/core.wasm', directory(name) / 'core.wasm']
            p = run(command, env=env, capture_output=True, text=True)
            results.append(dict(name=name, data=json.loads(p.stdout)))
            out.seek(0)
            json.dump(results, out, indent=2)
            out.truncate()
            out.flush()
    partial.rename(output)


def wasm_shapes(engine, passes, names):
    output = OUT / f'shapes-{engine}-{passes}.json'
    if output.exists(): raise RuntimeError('shape confirmation exists')
    partial = output.with_suffix('.partial.json')
    rows = []
    with partial.open('x') as out:
        for pass_id in range(passes):
            for name in names:
                runs = name.startswith('run-') or name == 'hybrid-cold'
                cm = name not in ['legacy-lut', 'legacy-mask']
                corpus = 'tldr' if runs else 'curl'
                selected = OUT / f'{corpus}-{"cm" if cm else "md"}-active.files'
                cases = [('active', cm, selected.read_text().splitlines()),
                         ('inert', True, (OUT / 'tldr-cm-inert.files').read_text().splitlines()) if runs else
                         ('other-dialect', not cm, selected.read_text().splitlines()),
                         ('wrapped', cm, ['test/cases/mobydick-hard.md'])]
                if not runs:
                    # Same dialect, real inline work, but no visits to the
                    # changed classifier arm: stronger than wrapped prose alone.
                    cases.append(('tldr-inert', cm, (OUT / f'tldr-{"cm" if cm else "md"}-inert.files').read_text().splitlines()))
                for shape, dialect, files in cases:
                    values = [None, None]
                    for v in ([1, 0] if pass_id % 2 else [0, 1]):
                        binary = directory(name if v else 'baseline') / 'core.wasm'
                        p = run([engine, 'benchmark/wasm-build.mjs', '--measure', binary, 'cm' if dialect else 'md'],
                                input=json.dumps([dict(name=shape, files=files)]),
                                env={**os.environ, 'WASM_BENCH_WARM_MS': '2000'}, capture_output=True, text=True)
                        values[v] = json.loads(p.stdout)[0]
                    assert values[0]['signature'] == values[1]['signature']
                    rows.append(dict(name=name, pass_id=pass_id, shape=shape, cm=dialect, values=values))
                out.seek(0); json.dump(rows, out, indent=2); out.truncate(); out.flush()
    partial.rename(output)


def aa(passes):
    label = os.environ.get('INLINE_RUN_LABEL', '')
    if label and not label.replace('-', '').replace('_', '').isalnum(): raise ValueError('invalid run label')
    suffix = '-' + label if label else ''
    output = OUT / f'aa-native-{passes}{suffix}.json'
    with output.open('x') as out:
        run(['node', 'benchmark/compare-native.mjs', BASE / 'baseline/native', BASE / 'baseline/native'],
            env={**os.environ, 'PERF_PASSES': str(passes), 'PERF_WORKLOADS': 'curl,tldr'}, stdout=out)


def wasm_function_index(path, function):
    data = path.read_bytes()
    assert data[:8] == b'\0asm\1\0\0\0'
    def uint(pos):
        value, shift = 0, 0
        while True:
            byte = data[pos]; pos += 1
            value |= (byte & 127) << shift
            if not byte & 128: return value, pos
            shift += 7
    def string(pos):
        size, pos = uint(pos)
        return data[pos:pos+size].decode(), pos+size
    pos = 8
    while pos < len(data):
        section = data[pos]; size, pos = uint(pos+1); end = pos+size
        if section == 0:
            name, cursor = string(pos)
            if name == 'name':
                while cursor < end:
                    subsection = data[cursor]; n, cursor = uint(cursor+1); subend = cursor+n
                    if subsection == 1:
                        count, cursor = uint(cursor)
                        for _ in range(count):
                            index, cursor = uint(cursor); name, cursor = string(cursor)
                            if name == function: return index
                    cursor = subend
        pos = end
    raise ValueError(f'{function} not named in {path}')


def jit_inspect(names):
    # DIAGNOSTIC ONLY: force optimizing compilation to inspect code, never use
    # the worker's timing output as shipping-runtime evidence. Run separately
    # from throughput work; even diagnostic parsing must not compete with it.
    for name in names:
        binary = directory(name) / 'core-names.wasm'
        index = wasm_function_index(binary, 'scan_inline')
        path = OUT / f'jit-{name}.txt'
        with path.open('x') as out:
            run(['node', '--no-liftoff', f'--print-wasm-code-function-index={index}',
                 'benchmark/wasm-build.mjs', '--measure', binary, 'md'],
                input=json.dumps([dict(name='diagnostic-only', files=(OUT / 'curl-cm-active.files').read_text().splitlines())]),
                env={**os.environ, 'WASM_BENCH_WARM_MS': '0'}, text=True, stdout=out, stderr=subprocess.STDOUT)


def phase_inspect(names):
    # Separate diagnostics, never fed to compare-wasm or an adoption table.
    # Preserve the worker's setup/calibration/warmup and resident-input parsing;
    # add CPU/preemption records outside each batch clock plus V8/GC traces.
    worker = OUT / 'phase-worker.mjs'
    s = (ROOT / 'benchmark/wasm-build.mjs').read_text()
    s = exp.replace(s, '    for (const workload of workloads) {', '''    for (const workload of workloads) {
        let phase = 'setup';
        console.error(JSON.stringify({diagnostic:'workload', name:workload.name, at:performance.now()}));''')
    s = exp.replace(s, '            const start = performance.now();', '''            const cpu = process.cpuUsage(), usage = process.resourceUsage();
            const start = performance.now();''')
    s = exp.replace(s, '            return performance.now() - start;', '''            const elapsed = performance.now() - start;
            const delta = process.cpuUsage(cpu), after = process.resourceUsage();
            console.error(JSON.stringify({diagnostic:'batch', workload:workload.name, phase,
                wallMs:elapsed, cpuMs:(delta.user+delta.system)/1000,
                involuntary:after.involuntaryContextSwitches-usage.involuntaryContextSwitches,
                minorFaults:after.minorPageFault-usage.minorPageFault, at:performance.now()}));
            return elapsed;''')
    s = exp.replace(s, '        let n = 1, elapsed;', "        phase = 'calibration';\n        let n = 1, elapsed;")
    s = exp.replace(s, '        const warmStart = performance.now();', "        phase = 'warmup';\n        const warmStart = performance.now();")
    s = exp.replace(s, '        const samples = Array.from(', "        phase = 'sample';\n        const samples = Array.from(")
    if worker.exists():
        assert worker.read_text() == s
    else: worker.write_text(s)
    workloads = [dict(name='prose', files=['test/cases/mobydick.md']),
                 dict(name='wrapped', files=['test/cases/mobydick-hard.md']),
                 dict(name='curl', files=(ROOT / '.benchmark-cache/corpora/curl/files.txt').read_text().splitlines())]
    for name in names:
        with (OUT / f'phase-{name}.txt').open('x') as out:
            run(['node', '--trace-wasm-compilation-times', '--trace-gc', worker, '--measure', directory(name) / 'core.wasm', 'cm'],
                input=json.dumps(workloads), text=True, stdout=out, stderr=subprocess.STDOUT,
                env={**os.environ, 'WASM_BENCH_WARM_MS': '2000'})


def operations_build():
    assert_source()
    if (OUT / 'operations-inline').exists(): raise RuntimeError('operation binaries exist; use a fresh directory')
    dest = OUT / 'operations-helpers'
    if not dest.exists():
        exp.OUT = OUT
        dest = exp.snapshot('operations-helpers')
        s = source('helpers')
        # Force primitive inlining too: the kernel should not measure per-event calls.
        for fn in ['exp_range', 'exp_bitset', 'cm_flank_space', 'cm_flank_punct']:
            s = s.replace('static inline u8 ' + fn, 'static __attribute__((always_inline)) inline u8 ' + fn)
            s = s.replace('static inline b32 ' + fn, 'static __attribute__((always_inline)) inline b32 ' + fn)
        (dest / 'src/parser.c').write_text(s)
    flags = ['-O2', '-ffreestanding', '-fno-vectorize', '-fno-slp-vectorize', '-I' + str(dest / 'src')]
    c = ROOT / 'benchmark/inline-operations.c'
    for suffix, extra in [('inline', []), ('block16-inline', ['-mllvm=-align-all-nofallthru-blocks=4']),
                          ('sanitize-inline', ['-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer'])]:
        run(['clang', *flags, *extra, c, '-o', OUT / ('operations-' + suffix)])
    run(['clang', *flags, '-S', c, '-o', OUT / 'operations-native-inline.s'])
    # Isolated kernel only. This does not change shipping WASM's build recipe.
    wasm_cc = os.environ.get('WASM_CC', '/opt/homebrew/opt/llvm/bin/clang')
    run([wasm_cc, '--target=wasm32', '-Os', '-flto', '-ffreestanding', '-nostdlib', '-msimd128',
         '-I' + str(dest / 'src'), c, '-Wl,--no-entry', '-Wl,--export=ops_kernel', '-Wl,--export=ops_verify',
         '-Wl,--export=ops_buffer', '-Wl,--export-memory', '-Wl,-z,stack-size=65536',
         '-Wl,--initial-memory=8519680', '-Wl,--max-memory=8519680', '-o', OUT / 'operations-inline.wasm'])


if __name__ == '__main__':
    action, *args = sys.argv[1:]
    if action == 'refine': refine(args)
    elif action == 'prepare': prepare()
    elif action == 'source-check': source_check()
    elif action == 'shape-build': shape_build()
    elif action == 'operations-build': operations_build()
    elif action == 'confirm': compare(args[0], int(args[1]), args[2:])
    elif action == 'wasm-shapes': wasm_shapes(args[0], int(args[1]), args[2:])
    elif action == 'aa': aa(int(args[0]))
    elif action == 'jit-inspect': jit_inspect(args)
    elif action == 'phase-inspect': phase_inspect(args)
    elif action == 'pads': placements(False)
    elif action == 'hold-build': placements(True)
    elif action == 'shapes': shapes()
    elif action == 'pad-shapes': shapes('pads')
    elif action == 'hold-shapes': shapes('hold')
    else: raise SystemExit('expected prepare|refine|source-check|shape-build|operations-build|confirm|pads|hold-build|shapes|pad-shapes|hold-shapes')
