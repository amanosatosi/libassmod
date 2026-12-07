"""Render the Actions artifact as reviewable tables. Also accepts decoded job logs."""
import json
import sys
from pathlib import Path
from runpy import run_path

root = Path('results')
bench = run_path(str(Path(__file__).with_name('contour-bench.py')))
cases = bench['CASES']
release, probes = {}, {}
if len(sys.argv) > 1:
    lines = Path(sys.argv[1]).read_text(encoding='utf-8').splitlines()
    for line in lines:
        if ' RESULT ' in line:
            h, name, *data = line.split(' RESULT ')[1].split()
            release[int(h), name] = list(map(float, data))
        if ' PROFILE ' in line:
            h, name, side, *data = line.split(' PROFILE ')[1].split()
            probes[int(h), name, int(side)] = data
    target = Path(sys.argv[2])
    identity = sys.argv[3:]
else:
    for line in (root/'measure.jsonl').read_text().splitlines():
        h, name, samples = json.loads(line)
        a, b = map(bench['summarize'], samples)
        release[h, name] = a+b+[100*(1-b[0]/a[0]), a[0]/b[0]]
    for line in (root/'profile.jsonl').read_text().splitlines():
        h, name, profiles = json.loads(line)
        for side, row in enumerate(profiles):
            probes[h, name, side] = [*row['stats'], row['rss']] + [
                f'{v[0]}/{v[1]//1000}' for k, v in row.items() if k not in ('stats', 'rss')]
    target = root/'report.md'
    identity = (root/'environment.txt').read_text().splitlines()[:2]

out = ['# Direct RGBA contour measurements', '',
       f'Baseline `{identity[1]}` and candidate `{identity[0]}`.', '',
       'Three alternating release trials on one runner. Each latency pair shows baseline → candidate in ms. '
       'FPS is 1000 divided by mean latency. CPU is total process time in ms across measured frames. '
       'Peak is maximum process RSS in MiB. Positive savings indicate lower mean latency. '
       'The stress cases render 16 events with two animated rings each. Other cases render one event. '
       'Resize alternates resolutions starting at the indicated size.', '']


def table(headers):
    out.extend(['| ' + ' | '.join(headers) + ' |', '|' + '---|' * len(headers)])


def add(values):
    out.append('| ' + ' | '.join(map(str, values)) + ' |')


for h in (1080, 2160):
    for stress in (False, True):
        section = '16 events' if stress else 'single event'
        out.extend([f'## {h}p {section}', ''])
        table(['Workload', 'Mean', 'Median', 'P95', 'P99', 'Worst', 'FPS', 'CPU', 'Peak', 'Saved', 'Speedup'])
        for name in cases:
            if name.startswith('stress') != stress:
                continue
            r = release[h, name]
            assert len(r) == 18
            cells = []
            for i in range(8):
                digits = 4 if i < 5 else 2
                cells.append(f'{r[i]:.{digits}f} → {r[i+8]:.{digits}f}')
            add([name, *cells, f'{r[16]:.2f}%', f'{r[17]:.3f}×'])
        out.append('')

out.extend(['## Instrumented diagnostics', '',
    'Each row covers 12 frames including startup. B is baseline and C is candidate. '
    'Stage cells show calls / measured microseconds, exclusive of nested timed probes. '
    'RGB and alpha depth sampling share one counter. The last two sampling probes time one call in 256 '
    'and count every call. RGBA includes unsampled paint, packing and premultiplication. '
    'These diagnostics include probe overhead and are separate from the release measurements.', '',
    'Cache counts cover the general renderer caches. Peak cache is the largest observed single cache in bytes. '
    'Fields counts allocated ring maps. Adjacent counts shared inner boundaries. Boundary hits count '
    'cross-composite copies. Boundary frees include shutdown and reconfiguration. '
    'Allocation counts and requested bytes cover direct successful malloc, calloc and realloc calls '
    'in the statically linked code. Allocation time overlaps the containing stage.', ''])
groups = [
    ('Cache and memory', ['Hits', 'Misses', 'Cuts', 'Peak cache B', 'Fields', 'Adjacent', 'Allocs',
                          'Requested B', 'Allocator ns', 'Boundary hits', 'Boundary frees',
                          'Boundary peak B', 'RSS KiB']),
    ('Contour stages', ['Raster', 'Blur', 'Edge line', 'EDT line', 'Mask transform', 'Depth begin', 'Depth end']),
    ('Rendering stages', ['Outline', 'Bitmap', 'Composite', 'Coverage max', 'Ring subtraction',
                          'RGBA', 'Cache lookup', 'Depth samples', 'Slide samples'])]
for h in (1080, 2160):
    offset = 0
    for title, labels in groups:
        out.extend([f'### {h}p {title}', ''])
        table(['Case', 'Build', *labels])
        for name in cases:
            for side in (0, 1):
                data = probes[h, name, side]
                assert len(data) == 29
                add([name, 'BC'[side], *data[offset:offset+len(labels)]])
        offset += len(labels)
        out.append('')
target.write_text('\n'.join(out), encoding='utf-8')
