"""Generate identical script streams for release, profiling and differential runs."""
from pathlib import Path
import hashlib
import json
import statistics
import subprocess
import sys
import tempfile

FONT = 'compare/test/font1.ttf'
OUT = Path('results')
HEADER = """[Script Info]
ScriptType: v4.00+
PlayResX: 1920
PlayResY: 1080
ScaledBorderAndShadow: yes
[V4+ Styles]
Format: Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,Bold,Italic,Underline,StrikeOut,ScaleX,ScaleY,Spacing,Angle,BorderStyle,Outline,Shadow,Alignment,MarginL,MarginR,MarginV,Encoding
Style: Default,Pixel Operator Mono,58,&H00FFFFFF,&H0000FFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,1,2,0,5,20,20,20,1
[Events]
Format: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text
"""
CASES = """static colors alpha stops direction slide sharp width blur integer subpixel
border outer inner independent ten mixed box box-motion anisotropic rotation scale
distort vector clip karaoke positioned thin stress cold repeat seek typing edit-color
edit-border resize ordinary perspective myanmar alpha-slide outer-small
rgb-only alpha-only box-stack""".split()
CONTROLS = 'static border outer inner independent ten box box-motion stress typing myanmar'.split()
CASES += [name+'-'+paint for name in CONTROLS for paint in ('solid', 'angle')]
TEXT = 'B8O Hole 09'
SHAPE = ('m 0 0 l 170 10 80 55 160 130 10 100 50 55 '
         'm 200 0 b 430 0 430 150 200 150 340 120 340 30 200 0 '
         'm 400 20 l 490 0 465 125 425 75 390 110')


def script(name, edit):
    case = name.removesuffix('-angle').removesuffix('-solid')
    count = 16 if case == 'stress' else 1
    rings = {'outer': 3, 'outer-small': 3, 'inner': 3, 'independent': 3, 'ten': 10,
             'mixed': 3, 'stress': 2}.get(case, 1)
    box = case.startswith('box')
    result = HEADER
    for event in range(count):
        pos = rf'\pos({240+480*(event%4)},{135+270*(event//4)})' if count > 1 else r'\pos(960,540)'
        if case in ('integer', 'subpixel'):
            pos = rf'\move(760,540,{1760 if case == "integer" else 779},540,0,1000)'
        tags = pos + (r'\fs46' if count > 1 else '')
        if box:
            tags += r'\bs4\boxr18\boxp18\bord0'
        anim = ''
        for i in range(1, rings+1):
            size = 'bbs' if box else 'bord' if i == 1 else f'{i}bs'
            rgb = 'bbgrd' if box else '3grd' if i == 1 else f'{i}bgrd'
            alpha = 'bbga' if box else '3gra' if i == 1 else f'{i}bga'
            width = 3 if rings == 10 else 6 if rings > 1 else 14
            if case == 'thin':
                width = .45
            if case == 'edit-border':
                width = 2 + edit * .37
            tags += rf'\{size}{width}'
            angle = name.endswith('-angle') or (case == 'mixed' and i == 2)
            d, a = ('35', '140') if angle else ('iso', 'osi') if i % 2 else ('osi', 'iso')
            if case == 'positioned':
                rgb, d = '1bpgrd', '760,480,1000,620,iso'
            if not name.endswith('-solid'):
                color = f'{edit*73961%16777216:06X}' if case == 'edit-color' else 'FF0010'
                if case != 'alpha-only':
                    tags += rf'\{rgb}({d},&H{color}&,45%,&H00FF00&,&H0000FF&)'
                if case != 'rgb-only':
                    tags += rf'\{alpha}({a},&H10&,&H90&)'
            if case == 'outer-small' and i == rings:
                anim += r'\3bs7.5'
            if (case in ('border', 'independent', 'stress', 'box-motion', 'thin', 'seek', 'myanmar') or
                    case == 'outer' and i == rings or case == 'inner' and i == 1):
                anim += rf'\{size}{(35 if rings == 1 else 9 + i*4 + event*.23)}'
        if case in ('slide', 'sharp', 'width'):
            width = 0 if case == 'sharp' else 1 + edit * .5 if case == 'width' else 9
            tags += rf'\3grds{width}\grdsdiso'
        if case == 'alpha-slide':
            tags += r'\3gras12\grdsdosi'
            anim += r'\3gra(iso,&HA0&,&H20&)'
        if case == 'perspective':
            tags += r'\mpersp(0.12,0.02,1,0.06,0.8,1,0.21,0.94)'
            anim += r'\bord24'
        if case == 'box-stack':
            tags += r'\2bbs8\2bbgrd(osi,&H80FF00&,&H0088FF&)\2bbga(iso,&H00&,&H70&)'
            anim += r'\2bbs23'
        anim += {
            'colors': r'\3grd(iso,&HFF00FF&,45%,&HFFFF00&,&HAAAAAA&)',
            'alpha': r'\3gra(osi,&HE0&,&H00&)',
            'stops': r'\3grd(iso,&HFF0010&,82%,&H00FF00&,&H0000FF&)',
            'direction': r'\3grd(osi,&HFF0010&,45%,&H00FF00&,&H0000FF&)',
            'blur': r'\blur7', 'rotation': r'\frz37\frx35\fry18',
            'scale': r'\fscx165\fscy143', 'anisotropic': r'\xbord38\ybord5',
            'distort': r'\distort(1,0,1.3,1,-0.15,1)\frz15',
            'vector': r'\bord28', 'clip': r'\bord27', 'mixed': r'\2bs23',
        }.get(case, '')
        if case in ('slide', 'sharp', 'width'):
            anim += r'\3grd(osi,&HFFFFFF&,&H880022&)'
        if case == 'clip':
            tags += r'\blur2\clip(850,498,1080,578)'
        if anim:
            tags += rf'\t(0,1000,{anim})'
        content = TEXT if count == 1 else f'B8O {event:02d}'
        if case == 'myanmar':
            result = result.replace('Pixel Operator Mono', 'Noto Sans Myanmar')
            content = 'မြန်မာစာ စမ်းသပ်ချက်'
        if case == 'typing':
            content = ('Editing subtitles with holes 80. ' * 4)[:1+edit]
        if case == 'vector':
            tags += r'\p1'
            content = SHAPE
        if case == 'karaoke':
            content = r'{\kf50}B8O {\kf50}Hole'
        if case == 'ordinary':
            tags = pos + r'\bord2'
        result += f'Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{{{tags}}}{content}\n'
    return result.encode()


def stream(name, h, frames):
    output = bytearray()
    for i in range(frames):
        edit = name.startswith(('typing', 'edit-', 'width'))
        s = script(name, i) if not i or edit else b''
        now = 50 + 900*i//frames
        if name == 'seek':
            now = [730, 51, 888, 305, 51, 499, 1, 996][i % 8]
        if name == 'repeat':
            now = 471
        height = 3240-h if name == 'resize' and i%2 else h
        timed = name == 'cold' or i >= 2
        output.extend(f'{height} {now} {len(s)} {int(timed)}\n'.encode()+s)
    return output


def invoke(exe, name, inputs, mode=None, **kw):
    font = 'test/fonts/NotoSansMyanmar-Regular.ttf' if name.startswith('myanmar') else FONT
    return subprocess.run([exe, mode or ('cold' if name == 'cold' else 'bench'), font],
                          input=inputs, check=True, **kw)


def verify(name, h, binaries):
    inputs = stream(name, h, 8)
    hashes = []
    for exe in binaries:
        for mode in ('check', 'fresh'):
            with tempfile.TemporaryFile() as f:
                invoke(exe, name, inputs, mode, stdout=f)
                f.seek(0)
                hashes.append(hashlib.file_digest(f, 'sha256').hexdigest())
    print('verify', name, h, *hashes, flush=True)
    return len(set(hashes)) == 1


def profile(name, h, exe):
    run = invoke(exe, name, stream(name, h, 12), capture_output=True)
    rows = {k: list(map(int, v)) for k, *v in
            (line.split() for line in run.stderr.decode().splitlines())}
    rows['rss'] = int(run.stdout.split()[-1])
    return rows


def measure(name, h, binaries):
    frames = 26 if name.startswith('stress') else 66
    samples = [[], []]
    inputs = stream(name, h, frames)
    for trial in range(3):
        for j in range(2):
            run = invoke(binaries[j], name, inputs, capture_output=True)
            *lines, peak = run.stdout.splitlines()
            rows = [list(map(float, line.split())) + [int(peak)] for line in lines]
            assert len(rows) == frames - (0 if name == 'cold' else 2)
            samples[j].append(rows)
    return samples


def summarize(trials):
    wall, cpu, rss = zip(*(row for trial in trials for row in trial))
    mean = statistics.mean(wall)
    q = statistics.quantiles(wall, n=100, method='inclusive')
    return [mean, statistics.median(wall), q[94], q[98], max(wall),
            1000/mean, sum(cpu), max(rss)/1024]


if __name__ == '__main__':
    OUT.mkdir(exist_ok=True)
    mode, *bins = sys.argv[1:]
    failures = []
    with (OUT / (mode + '.jsonl')).open('w') as f:
        for h in (1080, 2160):
            for name in CASES:
                if mode == 'verify':
                    if not verify(name, h, bins):
                        failures.append((name, h))
                    continue
                if mode == 'profile':
                    results = [profile(name, h, b) for b in bins]
                    candidate = results[1]
                    if name in ('static', 'colors', 'alpha', 'stops', 'direction',
                                'integer', 'slide', 'width', 'edit-color'):
                        assert candidate['stats'][4] == 1, (name, h, candidate)
                    if name in ('blur', 'box'):
                        assert candidate['stats'][9] > 0, (name, h, candidate)
                    if name == 'stress':
                        assert candidate['stats'][4] == 12 * 16 * 2, (name, h, candidate)
                    if name.endswith(('-angle', '-solid')) or name == 'ordinary':
                        assert not candidate['stats'][4], (name, h, candidate)
                    for i, r in enumerate(results):
                        print('PROFILE', h, name, i, *r['stats'], r['rss'],
                              *[f'{v[0]}/{v[1]//1000}' for k, v in r.items()
                                if k not in ('stats', 'rss')], flush=True)
                else:
                    results = measure(name, h, bins)
                    a, b = map(summarize, results)
                    print('RESULT', h, name, *(f'{x:.4f}' for x in
                          a+b+[100*(1-b[0]/a[0]), a[0]/b[0]]), flush=True)
                print(json.dumps([h, name, results]), file=f, flush=True)
    if failures:
        sys.exit(f'RGBA mismatches: {failures}')
