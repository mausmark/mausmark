"""Summarize local evidence without replacing the raw independent passes.

python3 benchmark/inline-summary.py > .benchmark-cache/profiles/inline-20261026/summary.json
"""
from collections import defaultdict
import json
import os
from pathlib import Path
import re
import statistics
import subprocess

root = Path(os.environ.get('INLINE_EXPERIMENT_DIR', '.benchmark-cache/profiles/inline-20261026'))
base = json.loads((root / 'baseline/baseline.json').read_text())
result = {'provenance': {k: base[k] for k in ['revision', 'cpu', 'os', 'hashes', 'warmMs']},
          'baseline': [], 'profiles': [], 'diagnostics': [], 'variants': {}}
for r in base['native']:
    samples = list(map(float, re.search(r'AST samples \(us/doc\):([^\n]+)', r['output'])[1].split()))
    result['baseline'].append(dict(name=r['name'], dialect=r['dialect'], nativeUs=statistics.median(samples), astHash=r['hash']))
for runtime in base['wasm']:
    for r in runtime['workloads']:
        row = next(b for b in result['baseline'] if b['name'] == r['name'] and b['dialect'] == runtime['dialect'])
        row[runtime['engine'] + 'Us'] = r['usPerDocument']
        row[runtime['engine'] + 'Signature'] = r['signature']
        row['documents'], row['bytes'] = r['documents'], r['bytes']
for p in sorted((root / 'baseline').glob('sample-*.txt')):
    text = p.read_text().split('Sort by top of stack, same collapsed (when >= 5):')[1].split('Binary Images:')[0]
    counts = dict((name, int(n)) for name, n in re.findall(r'(\w+)  \(in profile\)\s+(\d+)', text))
    total = sum(counts.values())
    result['profiles'].append(dict(name=p.stem, leafSamples=counts, total=total,
                                   percent={n: round(c / total * 100, 2) for n, c in counts.items()}))
for r in json.loads((root / 'diagnostics-v2/diagnostics.json').read_text()):
    runs = defaultdict(lambda: defaultdict(int))
    neighbors = defaultdict(int)
    angles = defaultdict(int)
    scans = defaultdict(int)
    totals = []
    rejects = defaultdict(int)
    for line in r['csv']:
        a = line.split(',')
        if a[0] == 'run':
            runs[a[1]][a[2]] += int(a[-1])
            neighbors[f'{a[1]}/{a[3]}/{a[4]}'] += int(a[-1])
        elif a[0] == 'angle':
            angles[f'{a[1]}/{a[2]}/{a[3]}/{a[4]}'] += int(a[-1])
        elif a[0] == 'scan':
            scans[f'{a[1]}/{a[2]}/{a[3]}'] += int(a[-1])
        elif a[0] == 'reject-site':
            rejects[f'{a[1]}/{a[2]}/{a[3]}'] += int(a[-1])
        else:
            totals.append(line)
    result['diagnostics'].append(dict(name=r['name'], dialect=r['dialect'], astHash=r['hash'], runs=runs, neighbors=neighbors, angles=angles, scans=scans, rejects=rejects, totals=totals))
for variant in ['range', 'bitset', 'lut', 'pair', 'legacy-lut', 'run-short', 'run-wide', 'run-hybrid']:
    folder = root / variant
    entry = {'metadata': json.loads((folder / 'metadata.json').read_text()), 'wasmBytes': (folder / 'core.wasm').stat().st_size, 'comparisons': {}}
    size = subprocess.check_output(['size', '-m', str(folder / 'native')], text=True)
    entry['nativeTextBytes'] = int(re.search(r'Section __text: (\d+)', size)[1])
    for path in sorted(folder.glob('*.json')):
        if path.name == 'metadata.json':
            continue
        data = json.loads(path.read_text())
        rows = []
        if 'rows' in data:
            for r in data['rows']:
                changes = [m['throughputChangePercent'] for m in r['measurements']]
                if path.stem.startswith('native-block16'):
                    changes = [(1 / (1 + x / 100) - 1) * 100 for x in changes]
                rows.append(dict(name=r['name'], dialect='cm' if r['dialect'] else 'md', changes=changes, median=statistics.median(changes), wins=sum(x > 0 for x in changes)))
        elif 'results' in data:
            collected = defaultdict(list)
            for p in data['results']:
                for d in ['md', 'cm']:
                    a, b = [next(r for r in v if r['dialect'] == d)['workloads'] for v in p['measurements']]
                    for x, y in zip(a, b):
                        collected[(x['name'], d)].append((x['usPerDocument'] / y['usPerDocument'] - 1) * 100)
            for (name, dialect), changes in collected.items():
                rows.append(dict(name=name, dialect=dialect, changes=changes, median=statistics.median(changes), wins=sum(x > 0 for x in changes)))
        else:
            continue
        entry['comparisons'][path.stem] = rows
    result['variants'][variant] = entry
print(json.dumps(result, indent=2))
