"""Isolated inline-parser experiments; never modifies shipping source.

Run from repository root: python3 benchmark/inline-experiments.py baseline
Artifacts: .benchmark-cache/profiles/inline-20261026/<variant>/
All compilation is sequential. Generated snapshots retain exact parser inputs.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path.cwd()
OUT = ROOT / '.benchmark-cache/profiles/inline-20261026'


def run(args, cwd=ROOT, **kwargs):
    print('+', ' '.join(map(str, args)), file=sys.stderr, flush=True)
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


if __name__ == '__main__':
    name = sys.argv[1]
    if name != 'baseline':
        raise RuntimeError('unknown variant')
    dest = snapshot(name)
    build(dest)
    run(['clang', '-O2', '-g', '-fno-omit-frame-pointer', '-ffreestanding', '-Isrc', 'test/bench_ast_batch.c', '-o', 'profile'], dest)
