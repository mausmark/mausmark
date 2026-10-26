"""Sequential paired runs using existing comparison drivers.

python3 benchmark/inline-measure.py native 1 range bitset lut pair legacy-lut run-short run-wide run-hybrid
Use node/bun instead of native for WASM. PERF_WORKLOADS optionally screens a
subset; leave unset for five-workload confirmation. Never run two instances.
"""
import os
from pathlib import Path
import subprocess
import sys

root = Path(os.environ.get('INLINE_EXPERIMENT_DIR', '.benchmark-cache/profiles/inline-20261026')).resolve()
engine, passes, *variants = sys.argv[1:]
assert engine in ['native', 'native-align64', 'native-block16', 'node', 'bun'] and int(passes) > 0 and variants
env = {**os.environ, 'PERF_PASSES': passes, 'WASM_BENCH_WARM_MS': '2000'}
for name in variants:
    suffix = '-subset' if env.get('PERF_WORKLOADS') else ''
    output = root / name / f'{engine}-{passes}{suffix}.json'
    with output.open('x') as out:
        if engine.startswith('native'):
            pair = [root / 'baseline' / engine, root / name / engine]
            # Reverse the initial order for the second independent layout.
            if engine == 'native-block16':
                pair.reverse()
            args = ['node', 'benchmark/compare-native.mjs', *pair]
        else:
            args = [engine, 'benchmark/compare-wasm.mjs', root / 'baseline/core.wasm', root / name / 'core.wasm']
        subprocess.run(list(map(str, args)), env=env, stdout=out, check=True)
