"""Run already-built public-API harnesses; never build in this script."""
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys


def main():
    baseline, candidate, myanmar, latin = sys.argv[1:]
    affinity = None
    if hasattr(os, 'sched_getaffinity'):
        affinity = min(os.sched_getaffinity(0))
        os.sched_setaffinity(0, {affinity})
    frames, trials = 1000, 7
    results = {}
    furigana = os.environ.get('COMPARE_FURIGANA_MARGINS') == '1'
    workloads = ('ordinary', 'ordinary-overrides', 'furi-inline', 'furi-metadata',
                 'furi-zero-margin', 'furi-margin', 'furi-legacy-position') if furigana else (
                    'ordinary', 'ordinary-overrides', 'furi-inline', 'furi-metadata',
                    'vertical-inline', 'border-karaoke', 'gradient-inline',
                    'gradient-metadata', 'gradient-borders', 'box-scalar',
                    'box-asymmetric', 'ta-multiline', 'gradient-box-complex')
    events = 1 if furigana else 12
    for workload in workloads:
        samples = {'baseline': [], 'candidate': []}
        for trial in range(trials):
            order = ('baseline', 'candidate') if trial % 2 == 0 else ('candidate', 'baseline')
            for revision in order:
                binary = baseline if revision == 'baseline' else candidate
                # Match new geometry/layout against equivalent old syntax.
                reference = {} if os.environ.get('COMPARE_EXPRESSIONS') else {
                    'box-asymmetric': 'box-asymmetric-reference', 'ta-multiline': 'ta-explicit',
                    'furi-zero-margin': 'furi-inline', 'furi-margin': 'furi-inline'}
                source = reference.get(workload, workload) if revision == 'baseline' else workload
                run = subprocess.check_output(
                    [binary, myanmar, latin, str(frames), source, '1080', str(events), 'static'],
                    text=True)
                samples[revision].append(json.loads(run))
        checksums = {s['checksum'] for runs in samples.values() for s in runs}
        expected = 2 if workload == 'furi-margin' else 1
        if len(checksums) != expected:
            raise RuntimeError(f'{workload}: baseline/candidate render geometry differs')
        medians = {key: statistics.median(s['cpu_seconds'] for s in runs)
                   for key, runs in samples.items()}
        mad_percent = {key: 100 * statistics.median(abs(s['cpu_seconds'] - medians[key])
                                                   for s in runs) / medians[key]
                       for key, runs in samples.items()}
        results[workload] = {'samples': samples, 'median_cpu_seconds': medians,
                            'median_absolute_deviation_percent': mad_percent,
                            'change_percent': 100 * (medians['candidate'] / medians['baseline'] - 1)}
    inherited = results['furi-metadata']['samples']['candidate']
    inline = results['furi-inline']['samples']['candidate'][0]
    if any(s['checksum'] != inline['checksum'] for s in inherited):
        raise RuntimeError('Inherited ruby differs from inline ruby benchmark geometry')
    if os.environ.get('COMPARE_EXPRESSIONS'):
        for workload in ('timing', 'percent', 'geometry', 'combined', 'metadata'):
            samples = {'baseline': [], 'candidate': []}
            for trial in range(trials):
                order = ('baseline', 'candidate') if trial % 2 == 0 else ('candidate', 'baseline')
                for revision in order:
                    binary, prefix = (baseline, 'literal-') if revision == 'baseline' else (candidate, 'expr-')
                    run = subprocess.check_output(
                        [binary, myanmar, latin, str(frames), prefix + workload], text=True)
                    samples[revision].append(json.loads(run))
            checksums = {s['checksum'] for runs in samples.values() for s in runs}
            if len(checksums) != 1:
                raise RuntimeError(f'{workload}: expressions differ from literal controls')
            medians = {key: statistics.median(s['cpu_seconds'] for s in runs)
                       for key, runs in samples.items()}
            mad = {key: 100 * statistics.median(abs(s['cpu_seconds'] - medians[key])
                                               for s in runs) / medians[key]
                   for key, runs in samples.items()}
            results['expr-' + workload] = {
                'samples': samples, 'median_cpu_seconds': medians,
                'median_absolute_deviation_percent': mad,
                'change_percent': 100 * (medians['candidate'] / medians['baseline'] - 1),
            }
    report = {'platform': platform.platform(), 'compiler': subprocess.check_output(['cc', '--version'], text=True),
              'baseline_sha': os.environ.get('PERF_BASELINE_SHA', '014ed134c36b45f5ce2d4173964f02a221f0ad3b'),
              'candidate_sha': subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip(),
              'cpu_affinity': affinity, 'warmup_frames': 100, 'frames': frames, 'trials': trials,
              'results': results, 'inherited_ruby': inherited}
    Path('style-performance.json').write_text(json.dumps(report, indent=2) + '\n')
    lines = ['| Workload | Baseline median CPU s | Candidate median CPU s | Change | Baseline/candidate MAD |',
             '| --- | ---: | ---: | ---: | ---: |']
    for name, result in results.items():
        medians = result['median_cpu_seconds']
        mad = result['median_absolute_deviation_percent']
        lines.append(f"| {name} | {medians['baseline']:.6f} | {medians['candidate']:.6f} | {result['change_percent']:+.2f}% | {mad['baseline']:.2f}%/{mad['candidate']:.2f}% |")
    lines.append(f"\nInherited ruby median CPU s: {statistics.median(s['cpu_seconds'] for s in inherited):.6f}")
    lines.append(f'\nSeven alternating trials, one CPU, 100 warmup frames, 1000 timed frames, {events} active event(s); raw samples attached. Timing is informational because shared runners are noisy.')
    summary = '\n'.join(lines) + '\n'
    print(summary)
    Path('style-performance.md').write_text(summary)
    if os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(os.environ['GITHUB_STEP_SUMMARY'], 'a') as output:
            output.write(summary)


if __name__ == '__main__':
    main()
