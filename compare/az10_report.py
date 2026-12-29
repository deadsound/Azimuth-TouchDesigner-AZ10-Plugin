# SPDX-License-Identifier: MIT
"""Turns the measurements into results/report.html. Needs only numpy."""
import html
import json
import os
import zipfile

import numpy as np

import az10_system as system

COLOURS = {'AZ10 4:2:2': 1, 'AZ10 4:4:4': 2, 'NotchLC': 3, 'AZ10': 1}


def hitch_part(data):
    body = []
    for name in dict.fromkeys(r['name'] for r in data['runs']):
        for asked in (False, True):
            runs = [r for r in data['runs'] if r['name'] == name and r['asked'] == asked]
            if not runs:
                continue
            causes = [x['cause'] for r in runs for x in r['late'] if 'began' in r]  # results without it have the wrong place
            top = max(set(causes), key=causes.count) if causes else '-'
            cells = (name, 'Yes' if asked else 'No', '%d of %d' % (sum(r['skipped'] > 0 for r in runs), len(runs)), '%d' % sum(r['skipped'] for r in runs), '%.1f' % max(r['longest_ms'] for r in runs),
                     '%.1f' % np.mean([r['work_ms'] for r in runs]), '%.1f' % max(r['work_max_ms'] for r in runs), '%.2f' % max(r['node_max_ms'] for r in runs), top)
            body.append(['<td>%s</td>' % esc(c) for c in cells])
    return ('<h2>Skipped frames</h2><p>%d layers, 8 seconds a run, in mixed order. Driver asked means nvidia-smi read the GPU figures four times a second, as monitoring tools do.</p><div class="card">' % data['layers']
            + table(['Player', 'Driver<br>asked', 'Runs with<br>skips', 'Frames<br>skipped', 'Longest<br>frame, ms', 'TouchDesigner<br>work, ms', 'Worst<br>work, ms', 'Worst node<br>time, ms', 'Usual place'], body) + '</div>')


def memory_part(data):
    body = [['<td>%s</td>' % esc(r['name']), '<td>%.0f</td>' % r['used'][0]] + ['<td>%.0f</td>' % u for u in r['used'][1:]] + ['<td>%.0f</td>' % r['kept_each']] for r in data]
    return ('<h2>GPU memory after deleting players</h2><p>Each round plays two 4K layers, deletes them, waits, then reads the memory the whole graphics card has in use, in MB. '
            'A small rise in the first round is normal. Memory that keeps climbing is being lost.</p><div class="card">'
            + table(['Player', 'Before'] + ['Round %d' % i for i in range(1, 7)] + ['Kept by each player<br>after round 1'], body) + '</div>')
NAMES = {'good': 'Good', 'verygood': 'Very Good', 'excellent': 'Excellent', 'optimal': 'Optimal', 'best': 'Best'}

CSS = '''
:root{color-scheme:light;--bg:#f7f7f5;--card:#fff;--ink:#191919;--ink2:#5f5f5f;--line:#e2e2de;--s1:#257de0;--s2:#f47230;--s3:#00b894}
@media(prefers-color-scheme:dark){:root{color-scheme:dark;--bg:#101010;--card:#191919;--ink:#efefef;--ink2:#a5a5a5;--line:#333;--s1:#338ced;--s2:#e76624;--s3:#00a888}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.5 "Segoe UI",system-ui,sans-serif}
main{max-width:1120px;margin:0 auto;padding:32px 20px 80px}h1{font-size:30px;line-height:1.2;margin:0 0 6px}h2{font-size:21px;margin:44px 0 6px}h3{font-size:16px;margin:0 0 2px}
a{color:var(--s1)}p{margin:0 0 12px;max-width:74ch}.sub{color:var(--ink2)}.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:16px;margin:12px 0}
.two{display:grid;grid-template-columns:repeat(auto-fill,minmax(min(100%,430px),1fr));gap:14px}.two .card{margin:0}
.legend{display:flex;flex-wrap:wrap;gap:4px 18px;margin:8px 0;font-size:14px}.legend i{display:inline-block;width:12px;height:12px;border-radius:3px;margin-right:6px;vertical-align:-1px}
.scroll{overflow-x:auto}table{border-collapse:collapse;width:100%;font-size:14px;font-variant-numeric:tabular-nums}th,td{text-align:right;padding:6px 10px;border-bottom:1px solid var(--line);white-space:nowrap}
th:first-child,td:first-child{text-align:left}th{font-weight:600;color:var(--ink2);vertical-align:bottom}td.win{font-weight:700}svg{display:block;width:100%;height:auto}svg text{fill:var(--ink2);font-size:12px}
.shots{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,250px),1fr));gap:10px}.shots figure{margin:0}.shots img{width:100%;display:block;border-radius:4px;image-rendering:pixelated;background:#000}
.shots figcaption{font-size:13px;color:var(--ink2);padding-top:4px}.flag{border-left:4px solid var(--s2)}button{font:inherit;padding:6px 14px;border:1px solid var(--line);border-radius:6px;background:var(--card);color:var(--ink);cursor:pointer}
button[aria-pressed=true]{background:var(--ink);color:var(--card)}button:focus-visible{outline:2px solid var(--s1);outline-offset:2px}body:not(.stretch) .st,body.stretch .no{display:none}
#tip{position:fixed;pointer-events:none;background:var(--ink);color:var(--card);font-size:13px;line-height:1.4;padding:6px 10px;border-radius:6px;display:none;white-space:pre;z-index:9}
'''
JS = '''
const tip=document.getElementById('tip');document.addEventListener('pointermove',e=>{const t=e.target.closest('[data-tip]');if(!t){tip.style.display='none';return}
tip.textContent=t.dataset.tip;tip.style.display='block';const r=tip.getBoundingClientRect();tip.style.left=Math.max(4,Math.min(innerWidth-r.width-8,e.clientX+14))+'px';tip.style.top=(e.clientY+r.height+22>innerHeight?e.clientY-r.height-10:e.clientY+16)+'px'});
document.querySelectorAll('[data-mode]').forEach(b=>b.onclick=()=>{document.body.classList.toggle('stretch',b.dataset.mode==='stretch');document.querySelectorAll('[data-mode]').forEach(x=>x.setAttribute('aria-pressed',x.dataset.mode===b.dataset.mode))});
'''


def esc(s):
    return html.escape(str(s), quote=True)


def save_crops(folder, crops):
    out = os.path.join(folder, 'crops')
    os.makedirs(out, exist_ok=True)
    gains = {}
    for name, value in crops.items():
        key, codec, variant = name.split('|')
        if codec == 'gain':
            gains[key] = value
            continue
        for data, kind in zip(value, ('normal', 'stretch')):
            with open(os.path.join(out, '_'.join(x for x in (key, codec.lower(), variant, kind) if x) + '.png'), 'wb') as f:
                f.write(data)
    with open(os.path.join(out, 'gains.json'), 'w') as f:
        json.dump(gains, f)


def label(codec, variant):
    if codec == 'NotchLC':
        return 'NotchLC ' + NAMES.get(variant, variant)
    grid, q = variant.split('_q')
    return 'AZ10 4:%s:%s, quality %d' % (grid[1], grid[2], int(q))


def series(codec, variant):
    return 'NotchLC' if codec == 'NotchLC' else 'AZ10 4:%s:%s' % (variant[1], variant[2])


def ticks(low, high, count=5):
    span = max(high - low, 1e-9)
    step = 10 ** np.floor(np.log10(span / count))
    step *= next(m for m in (1, 2, 2.5, 5, 10) if span / (step * m) <= count)
    first = np.ceil(low / step - 1e-9) * step
    return [float(v) for v in np.arange(first, high + step * .01, step)]


def fmt(v, digits=1):
    return '%.*f' % (digits, v) if abs(v) < 1000 else '{:,.0f}'.format(v)


def tick_label(v):
    v = 0 if abs(v) < 1e-9 else v
    return '%g' % round(v, 4) if abs(v) < 10000 else '{:,.0f}'.format(v)


def legend(names):
    return '<div class="legend">' + ''.join('<span><i style="background:var(--s%d)"></i>%s</span>' % (COLOURS[n], esc(n)) for n in names) + '</div>'


def lines(data, x_title, y_title, y_low=None, y_high=None, x_ticks=None, dodge=0):
    """data: {series: [(x, y, tip)]}."""
    W, H, L, R, T, B = 520, 300, 52, 16, 26, 42
    xs, ys = [p[0] for d in data.values() for p in d], [p[1] for d in data.values() for p in d]
    x0, x1 = 0 if x_ticks is None else min(x_ticks) - .4, max(xs) * 1.06 if x_ticks is None else max(x_ticks) + .4
    pad = max((max(ys) - min(ys)) * .12, .5)
    y0, y1 = min(ys) - pad if y_low is None else y_low, max(ys) + pad if y_high is None else y_high
    X, Y = lambda v: L + (v - x0) / (x1 - x0) * (W - L - R), lambda v: H - B - (v - y0) / (y1 - y0) * (H - T - B)
    s = '<svg viewBox="0 0 %d %d" role="img" aria-label="%s against %s">' % (W, H, esc(y_title), esc(x_title))
    for v in ticks(y0, y1):
        s += '<line x1="%d" x2="%d" y1="%.1f" y2="%.1f" stroke="var(--line)"/><text x="%d" y="%.1f" text-anchor="end">%s</text>' % (L, W - R, Y(v), Y(v), L - 8, Y(v) + 4, tick_label(v))
    for v in x_ticks or ticks(x0, x1):
        s += '<text x="%.1f" y="%d" text-anchor="middle">%s</text>' % (X(v), H - B + 18, tick_label(v))
    s += '<text x="%d" y="14">%s</text><text x="%d" y="%d" text-anchor="end">%s</text>' % (0, esc(y_title), W - R, H - 6, esc(x_title))
    for k, (name, pts) in enumerate(data.items()):
        pts = [(p[0] + (k - (len(data) - 1) / 2) * dodge, p[1], p[2]) for p in sorted(pts)]  # equal values stay visible
        s += '<path d="M%s" fill="none" stroke="var(--s%d)" stroke-width="2" stroke-linejoin="round"/>' % (' L'.join('%.1f %.1f' % (X(p[0]), Y(p[1])) for p in pts), COLOURS[name])
        for p in pts:
            s += '<g data-tip="%s"><circle cx="%.1f" cy="%.1f" r="13" fill="transparent"/><circle cx="%.1f" cy="%.1f" r="5" fill="var(--s%d)" stroke="var(--card)" stroke-width="2"/></g>' % (esc(p[2]), X(p[0]), Y(p[1]), X(p[0]), Y(p[1]), COLOURS[name])
    return s + '</svg>'


def bars(rows, names, unit, digits=1):
    """rows: [(label, {series: value})]. Lower is better."""
    W, L, R, bh, gap = 1040, 230, 70, 14, 2
    high = max(v for _, d in rows for v in d.values()) or 1
    group = len(names) * (bh + gap) + 16
    H = group * len(rows) + 26
    s = '<svg viewBox="0 0 %d %d" role="img" aria-label="%s for each picture">' % (W, H, esc(unit))
    for v in ticks(0, high):
        x = L + v / high * (W - L - R)
        s += '<line x1="%.1f" x2="%.1f" y1="0" y2="%d" stroke="var(--line)"/><text x="%.1f" y="%d" text-anchor="middle">%s</text>' % (x, x, H - 22, x, H - 6, tick_label(v))
    for i, (name, d) in enumerate(rows):
        y = i * group + 6
        s += '<text x="%d" y="%.1f" text-anchor="end" style="fill:var(--ink);font-size:14px">%s</text>' % (L - 12, y + len(names) * (bh + gap) / 2 + 4, esc(name))
        for j, n in enumerate(names):
            if n not in d:
                continue
            w, yy = max(2., d[n] / high * (W - L - R)), y + j * (bh + gap)
            r = min(4., w / 2)
            s += '<g data-tip="%s"><path d="M%d %.1f h%.1f a%.1f %.1f 0 0 1 %.1f %.1f v%.1f a%.1f %.1f 0 0 1 -%.1f %.1f h-%.1f z" fill="var(--s%d)"/><text x="%.1f" y="%.1f">%s</text></g>' % (
                esc('%s\n%s: %s %s' % (name, n, fmt(d[n], 2), unit)), L, yy, w - r, r, r, r, r, bh - 2 * r, r, r, r, r, w - r, COLOURS[n], L + w + 6, yy + 11, fmt(d[n], digits))
    return s + '</svg>'


def table(head, body):
    return '<div class="scroll"><table><thead><tr>%s</tr></thead><tbody>%s</tbody></table></div>' % (''.join('<th>%s</th>' % h for h in head), ''.join('<tr>%s</tr>' % ''.join(row) for row in body))


def pair(a, b, digits, lower=True, slack=0.):
    """Two cells, the better one bold unless they are practically equal."""
    if a is None or b is None:
        return ['<td>%s</td>' % ('-' if v is None else fmt(v, digits)) for v in (a, b)]
    close = abs(a - b) <= slack
    first = (a < b) == lower and not close
    second = not first and not close
    return ['<td%s>%s</td>' % (' class="win"' if first else '', fmt(a, digits)), '<td%s>%s</td>' % (' class="win"' if second else '', fmt(b, digits))]


def quality_part(folder, data):
    rows, info = data['rows'], data['info']
    patterns = {p['key']: dict(p, set=s) for s, d in info['sets'].items() for p in d['patterns']}
    get = {(r['set'], r['codec'], r['variant'], r['key']): r for r in rows}
    def mean(set_name, codec, variant, field, group=None):
        """Average over a set, or one group of it. None if not measured."""
        v = [r[field] for r in rows if (r['set'], r['codec'], r['variant']) == (set_name, codec, variant) and (not group or patterns[r['key']]['group'] == group)]
        return float(np.mean(v)) if v else None
    variants = {}
    for r in rows:
        variants.setdefault(r['set'], []).append((r['codec'], r['variant'])) if (r['codec'], r['variant']) not in variants.get(r['set'], []) else None
    raw = info['width'] * info['height'] * 3 * 10 / 8 / 1e6
    s = '<h2>Picture quality</h2>'

    levels = [(label(r['codec'], r['variant']), r['levels']) for r in rows if r['key'] == 'grey_ramp' and 'levels' in r]
    notch_levels = [n for name, n in levels if name.startswith('NotchLC')]
    if notch_levels and max(notch_levels) <= 300:
        s += '<div class="card flag"><h3>Check: NotchLC was encoded from an 8-bit picture</h3><p>Its gray ramp has only %d brightness levels. NotchLC can store far more, so TouchDesigner passed it 8 bits. Encode the masters in Adobe Media Encoder instead before judging gradients. The readme says how.</p></div>' % max(notch_levels)
    elif notch_levels and max(notch_levels) <= 1100:
        s += '<div class="card flag"><h3>TouchDesigner shows NotchLC gray ramps at 10-bit</h3><p>NotchLC stores 12-bit brightness, but the Movie File In TOP delivers only %s gray levels, even with its pixel format set to 16-bit. The results here are what TouchDesigner shows. Other NotchLC players were not tested.</p></div>' % '{:,}'.format(int(max(notch_levels)))
    shifted = [(label(c, v), mean(st, c, v, 'shift')) for st in variants for c, v in variants[st] if (mean(st, c, v, 'shift') or 0) > 4]
    if shifted:
        s += '<div class="card flag"><h3>Check: colors are shifted overall</h3><p>%s. An even shift like this usually means a color setting differs, not a codec fault. Fix it before comparing PSNR or color error.</p></div>' % esc('; '.join('%s by %.1f steps' % x for x in shifted[:4]))

    # Size against quality, the fairest single view.
    s += '<p>Each point is one quality setting. Further up is closer to the master, further left is a smaller file, so the better codec is the line nearest the top left.</p>'
    s += legend(['AZ10 4:2:2', 'AZ10 4:4:4', 'NotchLC']) + '<div class="two">'
    for group, title in (('gradient', 'Gradients and glows'), ('detail', 'Detail, text and grain')):
        d = {}
        for codec, variant in variants.get('main', []):
            x, y = mean('main', codec, variant, 'bytes', group) / 1e6, mean('main', codec, variant, 'psnr', group)
            d.setdefault(series(codec, variant), []).append((x, y, '%s\n%.2f MB a picture\n%.1f dB' % (label(codec, variant), x, y)))
        s += '<div class="card"><h3>%s</h3><p class="sub">Average PSNR against size</p>%s</div>' % (title, lines(d, 'MB a picture', 'PSNR, dB'))
    s += '</div>'

    # Match file sizes: NotchLC Optimal against the AZ10 setting nearest in size.
    def nearest(set_name, target):
        options = [v for c, v in variants[set_name] if c == 'AZ10']
        return min(options, key=lambda v: abs(np.log(mean(set_name, 'AZ10', v, 'bytes') / target)))
    for set_name, title in (('main', 'Picture by picture at the nearest file size'), ('alpha', 'Transparency')):
        notch = [v for c, v in variants.get(set_name, []) if c == 'NotchLC']
        if not notch:
            continue
        no = 'optimal' if 'optimal' in notch else notch[-1]
        size = mean(set_name, 'NotchLC', no, 'bytes')
        az = nearest(set_name, size)
        size_a = mean(set_name, 'AZ10', az, 'bytes')
        s += '<h2>%s</h2><p>%s averages %.2f MB a picture. The nearest AZ10 setting is %s at %.2f MB. Bold marks the better number.</p>' % (title, label('NotchLC', no), size / 1e6, label('AZ10', az), size_a / 1e6)
        alpha = set_name == 'alpha'
        head = ['Picture', 'AZ10<br>MB', 'NotchLC<br>MB', 'AZ10<br>PSNR', 'NotchLC<br>PSNR', 'AZ10<br>color error', 'NotchLC<br>color error', 'AZ10<br>banding', 'NotchLC<br>banding']
        if alpha:
            head = head[:5] + ['AZ10<br>worst alpha error', 'NotchLC<br>worst alpha error', 'AZ10<br>alpha banding', 'NotchLC<br>alpha banding']
        body, tally = [], [0, 0, 0]
        for p in info['sets'][set_name]['patterns']:
            a, b = get.get((set_name, 'AZ10', az, p['key'])), get.get((set_name, 'NotchLC', no, p['key']))
            if not a or not b:
                continue
            main = pair(a['psnr'], b['psnr'], 1, lower=False, slack=.5)
            tally[0 if 'win' in main[0] else 1 if 'win' in main[1] else 2] += 1
            cells = ['<td>%s</td>' % esc(p['title'])] + pair(a['bytes'] / 1e6, b['bytes'] / 1e6, 2, slack=.01) + main
            if alpha:
                cells += pair(a['alpha_max'], b['alpha_max'], 2, slack=.05) + pair(a['alpha_steps'], b['alpha_steps'], 2, slack=.05)
            else:
                cells += pair(a['de_99'], b['de_99'], 2, slack=.05) + (pair(a['steps'], b['steps'], 2, slack=.1) if p['group'] == 'gradient' else ['<td>-</td>', '<td>-</td>'])
            body.append(cells)
        s += '<p><b>Closer to the master by PSNR: AZ10 on %d pictures, NotchLC on %d. Within half a decibel: %d.</b></p>' % tuple(tally)
        s += '<div class="card">' + table(head, body) + '</div>'
        if not alpha:
            s += '<p class="sub">Color error is CIEDE2000 for the worst 1% of pixels. About 1 is the smallest difference most people can see side by side. Banding is the largest false jump between neighbouring pixels, away from real edges, in 10-bit steps (0 to 1023).</p>'
            grads = [p for p in info['sets']['main']['patterns'] if p['group'] == 'gradient']
            rows_b = []
            for p in grads:
                d = {}
                for name, key in (('AZ10 4:2:2', ('main', 'AZ10', '422_q10', p['key'])), ('AZ10 4:4:4', ('main', 'AZ10', '444_q10', p['key'])), ('NotchLC', ('main', 'NotchLC', no, p['key']))):
                    if key in get:
                        d[name] = get[key]['steps']
                rows_b.append((p['title'], d))
            names = ['AZ10 4:2:2', 'AZ10 4:4:4', 'NotchLC']
            s += '<h2>Banding on gradients</h2><p>Largest false jump between neighbouring pixels, in 10-bit steps. Shorter is smoother. AZ10 is at its default quality 10, NotchLC at %s.</p>' % NAMES.get(no, no)
            s += '<div class="card">' + legend(names) + bars(rows_b, names, '10-bit steps') + '</div>'

    # Close-ups.
    crops = os.path.join(folder, 'crops')
    if os.path.isdir(crops):
        try:
            with open(os.path.join(crops, 'gains.json')) as f:
                gains = json.load(f)
        except OSError:
            gains = {}
        s += '<h2>Close-ups</h2><p>The same piece of each picture. Stretched contrast is raised equally for all, so steps too faint for this screen become visible.</p>'
        s += '<p><button data-mode="stretch" aria-pressed="true">Stretched contrast</button> <button data-mode="normal" aria-pressed="false">As it looks</button></p>'
        for key, p in patterns.items():
            figs = ''
            for codec, variant, name in (('master', '', 'Master, 16-bit'), ('az10', '422_q10', label('AZ10', '422_q10')), ('az10', '444_q10', label('AZ10', '444_q10')), ('notchlc', 'optimal', 'NotchLC Optimal'), ('notchlc', 'best', 'NotchLC Best')):
                base = '_'.join(x for x in (key, codec, variant) if x)
                if os.path.exists(os.path.join(crops, base + '_normal.png')):
                    figs += '<figure><img class="no" loading="lazy" src="crops/%s_normal.png" alt="%s"><img class="st" loading="lazy" src="crops/%s_stretch.png" alt="%s, stretched"><figcaption>%s</figcaption></figure>' % (base, esc(name), base, esc(name), esc(name))
            if figs:
                s += '<div class="card"><h3>%s</h3><p class="sub">%s.<span class="st"> Contrast raised %.1f times.</span>%s</p><div class="shots">%s</div></div>' % (esc(p['title']), esc(p['shows']), gains.get(key, 1), ' Shown: the alpha channel.' if p['group'] == 'alpha' else '', figs)

    # Everything, for people who want the numbers.
    head = ['Setting', 'Set', 'MB a picture', 'Against raw 10-bit', 'PSNR', 'Color error', 'Banding on gradients', 'Levels in the ramp']
    body = []
    for set_name in variants:
        for codec, variant in variants[set_name]:
            size = mean(set_name, codec, variant, 'bytes') / 1e6
            ramp = get.get((set_name, codec, variant, 'grey_ramp' if set_name == 'main' else 'alpha_ramp'), {})
            body.append(['<td>%s</td>' % esc(label(codec, variant)), '<td>%s</td>' % ('Pictures' if set_name == 'main' else 'Alpha'), '<td>%.2f</td>' % size, '<td>%.1f : 1</td>' % (raw * (4 / 3 if set_name == 'alpha' else 1) / size),
                         '<td>%.1f</td>' % mean(set_name, codec, variant, 'psnr'), '<td>%.2f</td>' % mean(set_name, codec, variant, 'de_99'), '<td>%.2f</td>' % mean(set_name, codec, variant, 'steps', 'gradient' if set_name == 'main' else None), '<td>%s</td>' % ('{:,}'.format(int(ramp['levels'])) if 'levels' in ramp else '-')])
    s += '<h2>Every setting</h2><div class="card">' + table(head, body) + '</div>'
    return s


def speed_part(data):
    s = '<h2>Playback in TouchDesigner</h2><p>%d x %d at %g fps on %s. Each layer carries its frame number, so this counts pictures that really arrived on the right frame. NotchLC is at Optimal, AZ10 at quality 10.</p>' % (data['width'], data['height'], data['rate'], esc(data['gpu']))
    if abs(data['rate'] - 60) > .5:
        s += '<div class="card flag"><h3>Check: the project does not run at 60 fps</h3><p>The clips are 60 fps. Set the project to 60 and measure again.</p></div>'
    runs = data['runs']
    def chart(field, title, text, low, high, digits=0):
        d = {}
        for r in runs:
            if r.get(field) is not None:
                d.setdefault(r['codec'], []).append((r['layers'], r[field], '%s, %d layers\n%s: %s' % (r['codec'], r['layers'], title, fmt(r[field], digits))))
        return '<div class="card"><h3>%s</h3><p class="sub">%s</p>%s</div>' % (title, text, lines(d, 'Layers', title, low, high, sorted({r['layers'] for r in runs}), .16)) if d else ''
    s += legend(list(dict.fromkeys(r['codec'] for r in runs))) + '<div class="two">' + chart('smooth', 'Pictures on time, %', 'Higher is better. 100 is perfectly smooth.', 0, 105)
    s += chart('gpu', 'GPU load, %', 'Whole graphics card, from the NVIDIA driver. Lower is better.', 0, 105) + '</div>'
    head = ['Player', 'Layers', 'On time', 'Late<br>pictures', 'Frames<br>skipped', 'Longest<br>frame, ms', 'Node time,<br>ms', 'Worst<br>node, ms', 'Frame<br>work, ms', 'Worst<br>work, ms', 'CPU<br>cores', 'GPU<br>load', 'GPU<br>MB', 'Watts']
    body = [['<td>%s</td>' % r['codec'], '<td>%d</td>' % r['layers'], '<td>%.1f%%</td>' % r['smooth'], '<td>%s</td>' % ('-' if r.get('late') is None else '%.1f%%' % r['late']), '<td>%d</td>' % r['td_skipped'], '<td>%.1f</td>' % r['longest_ms'], '<td>%.2f</td>' % r['cook_ms']]
            + ['<td>%s</td>' % ('-' if r.get(k) is None or (k == 'cook_max_ms' and r[k] > r['longest_ms']) else fmt(r[k], d)) for k, d in (('cook_max_ms', 2), ('frame_ms', 1), ('frame_max_ms', 1), ('cores', 1))]
            + ['<td>%s</td>' % ('-' if r[k] is None else fmt(r[k], 0) + u) for k, u in (('gpu', '%'), ('gpu_mb', ''), ('watts', ''))] for r in runs]
    s += '<div class="card">' + table(head, body) + '</div>'
    s += '<p class="sub">Node time is all players together. Frame work is TouchDesigner\'s processor time from the start to the end of a frame, of the %.1f ms there are. Close to %.1f it was mostly waiting for the display. Decoding runs beside it, on other threads and the GPU.</p>' % (1000 / data['rate'], 1000 / data['rate'])
    s += '<p class="sub">Late pictures are the ones a player missed while TouchDesigner itself kept time. Frames skipped are the ones TouchDesigner did not draw at all.</p>'
    loud = ['%s, %d layer%s (%.1f)' % (r['codec'], r['layers'], '' if r['layers'] == 1 else 's', r['others']) for r in runs if (r.get('others') or 0) > 1.5]
    if loud:
        s += '<p class="sub">Windows and other programs used more than 1.5 processor cores during these runs, in cores: %s.</p>' % esc('; '.join(loud))
    again = ['%s, %d layer%s (%s)' % (r['codec'], r['layers'], '' if r['layers'] == 1 else 's', ', '.join(str(x) for x in r['tries'])) for r in runs if len(r.get('tries', [])) > 1]
    if again:
        s += '<p class="sub">TouchDesigner skipped frames in these runs, so they were repeated up to three times and the best is shown. Frames skipped in each try: %s.</p>' % esc('; '.join(again))
    s += ''.join('<p>%s</p>' % esc(n) for n in data.get('notes', []))
    s += '<p>Data rate of one layer: ' + ', '.join('%s %.0f MB/s' % (k, v) for k, v in data['mbps'].items()) + '.</p>'
    if data.get('scrub'):
        s += '<h2>Jumping to a random frame</h2><p>From asking for a frame to seeing it, over 60 jumps.</p><div class="card">' + table(['Player', 'Typical, ms', 'Slowest 5%, ms', 'Longest frame, ms'], [
            ['<td>%s</td>' % r['codec'], '<td>%.0f</td>' % r['typical_ms'], '<td>%.0f</td>' % r['slow_ms'], '<td>%.0f</td>' % r['longest_frame_ms']] for r in data['scrub']]) + '</div>'
        s += '<p class="sub">Movie File In waits for a frame for a short time by default, which can hold up TouchDesigner. AZ10 Movie In waits up to 8 ms after a jump. Longest frame shows the effect.</p>'
    return s


def display_part(m):
    bad = [(d, system.problem(d['hz'])) for d in m.get('displays') or []]
    bad = [(d, text) for d, text in bad if text]
    if not bad:
        return ''
    return ('<div class="card flag"><h3>Check the display rate</h3>%s<p>Set it to exactly 60 Hz, or move TouchDesigner to a display that runs at 60 Hz.</p></div>'
            % ''.join('<p>%s%s: %s</p>' % (esc(d['name']), ', where TouchDesigner was' if d['here'] else '', esc(text)) for d, text in bad))


def display_rate(m):
    """The rate of the display TouchDesigner is on, or of all of them if that is not known."""
    all_ = m.get('displays') or []
    rates = dict.fromkeys('%.3f' % d['hz'] for d in [d for d in all_ if d['here']] or all_)
    return ', '.join(rates) + ' Hz' if rates else ''


def busy_text(m):
    """What else the computer was doing before the tests, if it was enough to matter."""
    b, out = m.get('busy') or {}, []
    if (b.get('others_percent') or 0) > 10:
        out.append('other programs used %.0f%% of the processor' % b['others_percent'])
    if (b.get('gpu_percent') or 0) > 20:
        out.append('the graphics card was already %.0f%% busy' % b['gpu_percent'])
    return ' and '.join(out)


def busy_part(m):
    text = busy_text(m)
    return '<div class="card flag"><h3>This computer was busy</h3><p>Before the tests began, %s. Close other programs and test again.</p></div>' % text if text else ''


def short_name(m):
    """The hardware, instead of the computer's own name."""
    out = str(m.get('gpu') or '').split(',')[0] + ', ' + str(m.get('cpu') or '-')
    for word in ('NVIDIA GeForce ', 'NVIDIA ', '(R)', '(TM)', '12th Gen ', '13th Gen ', '14th Gen ', ' with Radeon Graphics', ' CPU'):
        out = out.replace(word, '')
    return ' '.join(out.split('@')[0].split())


def summary(speed, m):
    """The speed results as a table for a web page or a GitHub issue. No names or paths."""
    b, windows = m.get('busy') or {}, str(m.get('windows', 'Windows'))
    build = windows.split('.')[2].split('-')[0] if windows.count('.') >= 2 else ''
    if build.isdigit():  # Python calls Windows 11 "Windows 10"
        windows = 'Windows %s build %s' % ('11' if int(build) >= 22000 else '10', build)
    say = lambda x, text: text % x if x is not None else 'unknown'
    out = ['**%s**' % short_name(m), '',
           '%s GB memory, GPU driver %s, %s, TouchDesigner %s, display %s, %s, tested %s' % (
               m.get('ram_gb') or '?', (str(m.get('gpu')) + ',').split(',')[1].strip() or '?', windows, speed['build'], display_rate(m) or 'unknown',
               {True: 'plugged in', False: 'ON BATTERY'}.get(m.get('mains'), 'power unknown'), str(m.get('date', ''))[:10]),
           'Before the tests: other programs used %s of the processor, and the graphics card was %s busy' % (say(b.get('others_percent'), '%.0f%%'), say(b.get('gpu_percent'), '%.0f%%')) if b else 'How busy the computer was before the tests was not recorded', '',
           '%d x %d at %g fps' % (speed['width'], speed['height'], speed['rate']), '',
           '| Player | Layers | Pictures on time | Frames skipped | GPU load | Processor cores | GPU memory, whole card | Power |', '|---|---:|---:|---:|---:|---:|---:|---:|']
    for r in sorted(speed['runs'], key=lambda r: (r['codec'], r['layers'])):
        out.append('| %s | %d | %.1f%% | %d%s | %s | %.1f | %s | %s |' % (
            r['codec'], r['layers'], r['smooth'], r['td_skipped'], ' (best of %d)' % len(r['tries']) if len(r.get('tries', [])) > 1 else '',
            say(r['gpu'], '%.0f%%'), r['cores'], say(r['gpu_mb'] and r['gpu_mb'] / 1000, '%.1f GB'), say(r['watts'], '%.0f W')))
    if speed.get('notes'):
        out += [''] + speed['notes']
    if speed.get('scrub'):
        out += ['', 'Random jump, typical: ' + ', '.join('%s %.0f ms' % (r['codec'], r['typical_ms']) for r in speed['scrub'])]
    return '\n'.join(out) + '\n'


def write_share(folder):
    """results_to_share.zip: the numbers without the computer's name, the log or any path."""
    m, speed = read(folder, 'machine.json') or {}, read(folder, 'speed.json')
    m = {k: v for k, v in m.items() if k != 'computer'}
    path = os.path.join(folder, 'results_to_share.zip')
    with zipfile.ZipFile(path + '.new', 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('machine.json', json.dumps(m, indent=1))
        if speed:
            z.writestr('summary.md', summary(speed, m))
        for name in ('speed.json', 'memory.json', 'quality.json', 'hitch.json'):
            data = read(folder, name)
            if data is not None:
                z.writestr(name, json.dumps(data, indent=1))
    os.replace(path + '.new', path)
    return path


def machine_line(m):
    """One line that says what this computer is."""
    gpu = ', driver '.join(x.strip() for x in str(m.get('gpu', '')).split(',')[:2])
    out = [m['computer'], gpu + (', %.0f GB' % (m['gpu_mb'] / 1024) if m.get('gpu_mb') else ''), str(m.get('cpu', '')), '%s GB memory' % m['ram_gb'] if m.get('ram_gb') else '',
           'TouchDesigner %s' % m.get('touchdesigner', ''), {True: 'plugged in', False: 'ON BATTERY'}.get(m.get('mains'), ''),
           'display %s' % display_rate(m) if display_rate(m) else '']
    return ' | '.join(x for x in out if x)


def read(folder, name):
    try:
        with open(os.path.join(folder, name), encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def page(title, meta, parts):
    return ('<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>%s</title><style>%s</style></head>'
            '<body class="stretch"><main><h1>%s</h1><p class="sub">%s</p>%s</main><div id="tip" role="status"></div><script>%s</script></body></html>') % (title, CSS, title, esc(meta), parts, JS)


def write_computers(root):
    """One page that puts every computer in the results folder side by side."""
    names, machines, wall, extra = sorted(os.listdir(root)), [], [], []
    for name in names:
        folder = os.path.join(root, name)
        speed, m = read(folder, 'speed.json'), read(folder, 'machine.json') or {'computer': name}
        if not speed:
            continue
        gpu, driver = ([x.strip() for x in str(m.get('gpu') or speed['gpu']).split(',')] + ['-'])[:2]
        cpu = str(m.get('cpu') or '-')
        for word in ('(R)', '(TM)', ' with Radeon Graphics', ' CPU', 'NVIDIA GeForce ', 'NVIDIA '):
            gpu, cpu = gpu.replace(word, ''), cpu.replace(word, '')
        machines.append(['<td>%s</td>' % esc(str(x)) for x in (name, gpu, driver, '%.0f GB' % (m['gpu_mb'] / 1024) if m.get('gpu_mb') else '-', cpu, '%s GB' % m['ram_gb'] if m.get('ram_gb') else '-',
                                                               speed['build'], {True: 'Mains', False: 'Battery'}.get(m.get('mains'), '-'), display_rate(m) or '-', m.get('date', '-')[:10])])
        jumps = {r['codec']: r['typical_ms'] for r in speed['scrub']}
        for codec in dict.fromkeys(r['codec'] for r in speed['runs']):
            runs = {r['layers']: r for r in speed['runs'] if r['codec'] == codec}
            smooth = 0
            for n in sorted(runs):
                if runs[n]['smooth'] < 99:
                    break
                smooth = n
            cells = []
            for n in (1, 2, 3, 4, 6, 8):
                r = runs.get(n)
                cells.append('<td>-</td>' if not r else '<td%s>%.0f%%%s</td>' % (' class="win"' if r['smooth'] >= 99 else '', r['smooth'], ' (%.0f%%)' % r['gpu'] if r.get('gpu') else ''))
            wall.append(['<td>%s</td>' % esc(name), '<td>%s</td>' % esc(codec)] + cells + ['<td>%d</td>' % smooth, '<td>%s</td>' % ('%.0f' % jumps[codec] if codec in jumps else '-')])
        extra += ['<p>%s: %s</p>' % (esc(name), esc(n)) for n in speed.get('notes', [])]
    parts = ('<h2>Computers</h2><div class="card">' + table(['Computer', 'Graphics card', 'Driver', 'GPU<br>memory', 'Processor', 'Memory', 'Touch-<br>Designer', 'Power', 'Display', 'Date'], machines) + '</div>'
             '<h2>60 fps layers in TouchDesigner</h2><p>Pictures on time, with GPU load in brackets. Bold is smooth, 99% or better. A dash means that count was not run.</p><div class="card">'
             + table(['Computer', 'Player'] + ['%d layer%s' % (n, 's' if n > 1 else '') for n in (1, 2, 3, 4, 6, 8)] + ['Smooth<br>layers', 'Random<br>jump, ms'], wall) + '</div>' + ''.join(extra))
    if not machines:
        parts = '<p>No speed results yet. Run the tests on a computer first.</p>'
    out = os.path.join(root, 'all_computers.html')
    with open(out, 'w', encoding='utf-8') as f:
        f.write(page('AZ10 and NotchLC on %d computer%s' % (len(machines), '' if len(machines) == 1 else 's'), '', parts))
    return out


def write(folder):
    parts, meta = '', ''
    path = os.path.join(folder, 'quality.json')
    if os.path.exists(path):
        with open(path) as f:
            q = json.load(f)
        meta = '%d x %d. Picture quality measured %s in TouchDesigner %s.' % (q['info']['width'], q['info']['height'], q['date'], q['build'])
        if 'formats' not in q:
            parts += '<div class="card flag"><h3>Measure Quality needs to run again</h3><p>These picture results were read with NotchLC at TouchDesigner\'s default pixel format. The kit now reads both codecs at 16-bit.</p></div>'
        parts += quality_part(folder, q)
    path = os.path.join(folder, 'speed.json')
    if os.path.exists(path):
        with open(path) as f:
            parts += speed_part(json.load(f))
    hitch = read(folder, 'hitch.json')
    if hitch and hitch['runs']:
        parts += hitch_part(hitch)
    path = os.path.join(folder, 'memory.json')
    if os.path.exists(path):
        with open(path) as f:
            parts += memory_part(json.load(f))
    parts += '''<h2>How this was measured</h2><p>Both codecs start from the same 16-bit pictures. NotchLC is encoded by TouchDesigner's own encoder at Notch's five quality levels. AZ10 is encoded by its open SDK.</p>
<p>Both are read back from the live operators inside TouchDesigner and compared with the 16-bit files on disk. Both operators are set to 16-bit fixed. The numbers describe what a show set up that way would display. NotchLC stores 12-bit brightness, 8-bit color and 8-bit alpha. AZ10 stores 10 bits of each.</p>
<p>The pictures are synthetic and picked to be difficult. They show where each codec bends, not an average show. Repeat the test with your own footage before choosing one.</p>'''
    if os.path.exists(os.path.join(folder, 'speed.json')):
        parts += '<h2>Share these results</h2><p>Attach <b>results_to_share.zip</b>, in the same folder as this page, to a <a href="https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new?template=results.yml">test results issue on GitHub</a>. It leaves out this computer\'s name, the log and all file paths.</p>'
    m = read(folder, 'machine.json')
    if m:
        parts = display_part(m) + busy_part(m) + parts
        if m.get('mains') is False:
            parts = '<div class="card flag"><h3>This computer was on battery</h3><p>Laptops slow the graphics card down on battery. Plug it in and measure the speed again.</p></div>' + parts
        meta = machine_line(m) + '. ' + meta
    out = os.path.join(folder, 'report.html')
    with open(out, 'w', encoding='utf-8') as f:
        f.write(page('AZ10 and NotchLC in TouchDesigner', meta, parts))
    return out
