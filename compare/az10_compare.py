# SPDX-License-Identifier: MIT
"""AZ10 and NotchLC side by side in TouchDesigner: viewer, encoder, measurements.

build() makes the component. Its Execute DAT calls tick() once a frame. Long
jobs are generators that do a little work and yield until the next frame.
"""
import gc
import json
import platform
import re
import os
import random
import shutil
import subprocess
import time
import traceback

import numpy as np
import td

import az10_metrics as metrics
import az10_report as report
import az10_system as system

NOTCH = [('good', 0.0), ('verygood', 0.285), ('excellent', 0.575), ('optimal', 0.862), ('best', 1.0)]
VIEWS = [('wipe', 'Wipe: AZ10 left, NotchLC right'), ('az10', 'AZ10'), ('notchlc', 'NotchLC'), ('master', 'Master'),
         ('stretch', 'Stretched contrast, wipe (shows banding)'), ('difference', 'Difference from master, wipe')]
LAYERS = (1, 2, 3, 4, 6, 8)
SPEED_PICTURES = 150  # length of the NotchLC speed clip, about 1 GB at 4K

SHADER = '''
uniform float uView, uWipe, uGain, uZoom;
uniform vec2 uCenter;
out vec4 fragColor;
vec4 pick(int i, vec2 uv) {
    if (i == 0) return texture(sTD2DInputs[0], uv);
    if (i == 1) return texture(sTD2DInputs[1], uv);
    return texture(sTD2DInputs[2], uv);
}
vec3 over(vec4 c, vec2 uv) {
    vec2 q = floor(uv * uTD2DInfos[0].res.zw / 48.0);
    return c.rgb * c.a + mix(0.18, 0.30, mod(q.x + q.y, 2.0)) * (1.0 - c.a);
}
void main() {
    vec2 st = vUV.st;
    vec2 uv = (st - 0.5) / uZoom + uCenter;
    vec2 size = uTD2DInfos[0].res.zw;
    if (uZoom > 1.5) uv = (floor(uv * size) + 0.5) / size;   // square pixels when zoomed in
    int view = int(uView + 0.5);
    int side = st.x < uWipe ? 1 : 2;
    if (view == 1) side = 1;
    if (view == 2) side = 2;
    if (view == 3) side = 0;
    vec3 c = over(pick(side, uv), uv);
    if (view >= 4) {
        vec3 m = over(pick(0, uv), uv);
        vec3 mid = vec3(0.0);
        for (int j = -4; j <= 4; j++) for (int i = -4; i <= 4; i++) { vec2 at = uv + vec2(i, j) * 12.0 / size; mid += over(pick(0, at), at); }
        c = view == 4 ? (c - mid / 81.0) * uGain + 0.5 : abs(c - m) * uGain;
    }
    if (view == 0 || view >= 4) if (abs(st.x - uWipe) < 0.0006) c = vec3(1.0);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) c = vec3(0.0);
    fragColor = TDOutputSwizzle(vec4(c, 1.0));
}
'''

# Reads the frame number blocks of up to eight layers, one row of 16 each.
def _barcode_shader(layers):
    rows = ''.join('    if (row == %d) c = texture(sTD2DInputs[%d], at);\n' % (i, i) for i in range(layers))
    return '''
uniform vec2 uBlock;
out vec4 fragColor;
void main() {
    int col = int(gl_FragCoord.x), row = int(gl_FragCoord.y);
    vec2 at = vec2((float(col) + 0.5) * uBlock.x, 1.0 - 0.5 * uBlock.y);
    vec4 c = vec4(0.0);
''' + rows + '''    fragColor = TDOutputSwizzle(vec4(c.rgb, 1.0));
}
'''


def _mix_shader(layers):
    # A plain two by two (or more) wall, so every layer is really drawn.
    lines = ''.join('    c += texture(sTD2DInputs[%d], fract(vUV.st * 3.0 + vec2(%d.0 / 8.0))) * %.4f;\n' % (i, i, 1 / layers) for i in range(layers))
    return 'out vec4 fragColor;\nvoid main() {\n    vec4 c = vec4(0.0);\n' + lines + '    fragColor = TDOutputSwizzle(c);\n}\n'


def set_menu(par, names, labels):
    """TouchDesigner refuses menus with a blank entry, so neither list has one."""
    par.menuNames = [str(n) for n in names]
    par.menuLabels = [str(x) or str(n) for x, n in zip(labels, names)]


def computer_name():
    name = re.sub(r'[^A-Za-z0-9._-]+', '_', platform.node()).strip('._')
    return name or 'computer'


def results_folder(folder):
    """Each computer keeps its own results, so one folder can visit several."""
    path = os.path.join(folder, 'results', computer_name()).replace('\\', '/')
    os.makedirs(path, exist_ok=True)
    return path


def read_driver(path):
    """Averages of what nvidia-smi wrote: GPU load, memory, power and clock."""
    rows = []
    with open(path) as f:
        for line in f:
            try:
                rows.append([float(v) for v in line.split(',')])
            except ValueError:
                pass
    return np.mean(rows, 0).tolist() if rows else [None] * 4


class Stop(Exception):
    """A problem to show the user in one sentence."""


class Kit:
    def __init__(self, comp):
        self.comp = comp
        self.folder = comp.fetch('az10_folder')
        self.clips = os.path.join(self.folder, 'clips').replace('\\', '/')
        self.results = results_folder(self.folder)
        self.info = None
        self.job = None
        self.shown = None
        self.missing = set()
        self.view_set = None
        self.frame_end = 0.  # when TouchDesigner last finished a frame
        self.lists = None

    # --- small helpers -----------------------------------------------------
    def log(self, text):
        line = time.strftime('%H:%M:%S ') + text
        print('AZ10 compare:', text)
        with open(self.results + '/compare_log.txt', 'a', encoding='utf-8') as f:
            f.write(line + '\n')

    def status(self, text):
        par = self.comp.par.Status
        try:
            par.val = text
        except Exception:  # a build that also locks read-only parameters for scripts
            par.readOnly = False
            par.val = text

    def setp(self, node, value, *names):
        """Sets the first of these parameters that exists. Logs what is there if none does."""
        for name in names:
            par = getattr(node.par, name, None)
            if par is not None:
                par.val = value
                return True
        key = (node.type if hasattr(node, 'type') else str(node), names)
        if key not in self.missing:
            self.missing.add(key)
            self.log('%s has no parameter %s. It has: %s' % (node.path, names, ' '.join(p.name for p in node.pars())))
        return False

    def pulse(self, node, *names):
        for name in names:
            par = getattr(node.par, name, None)
            if par is not None:
                par.pulse()
                return
        self.log('%s has no pulse %s' % (node.path, names))

    def node(self, name):
        return self.comp.op(name)

    def set_names(self):
        return list(self.info['sets'])

    def pattern_list(self):
        out = []
        for set_name, s in self.info['sets'].items():
            for i, p in enumerate(s['patterns']):
                out.append((set_name, i, p))
        return out

    def notch_file(self, set_name, quality):
        return '%s/notchlc_%s_%s.mov' % (self.clips, set_name, quality)

    def load(self):
        path = os.path.join(self.clips, 'clips.json')
        if not os.path.isfile(path):
            return False
        self.info = metrics.load_clips(self.clips)
        return True

    # --- the two players and the master ------------------------------------
    def make_az10(self, parent, name, x, y, plugin=None):
        n = parent.create(td.cplusplusTOP, name)
        n.nodeX, n.nodeY = x, y
        self.setp(n, plugin or self.comp.par.Plugin.eval(), 'plugin')
        return n

    def ready_az10(self, n):
        """The plugin loads when the node first cooks, and TouchDesigner only
        cooks nodes that something uses, so ask until its parameters appear."""
        for i in range(600):
            if hasattr(n.par, 'File'):
                return
            n.cook(force=True)
            if i == 120:
                self.pulse(n, 'reinitpulse')
            yield
        raise Stop('The AZ10 plugin did not load. It needs an NVIDIA card and TouchDesigner 2025.33230 or a newer 2025 build. ' + str(n.errors()))

    def make_movie(self, parent, name, x, y):
        n = parent.create(td.moviefileinTOP, name)
        # Left alone, TouchDesigner opens NotchLC at 10 bits, or 8 with alpha.
        # 16 lets it show everything it stores, as the AZ10 operator does.
        self.setp(n, 'rgba16fixed', 'format')
        n.nodeX, n.nodeY = x, y
        return n

    def setup_az10_index(self, n):
        self.setp(n, 'index', 'Playmode')
        self.setp(n, 0, 'Premultiply')
        self.setp(n, 1, 'Waitforframe')

    def setup_movie_index(self, n):
        self.setp(n, 'specify', 'playmode')
        self.setp(n, 'indices', 'indexunit')
        self.setp(n, 'off', 'premultrgbbyalpha')

    # --- viewer ------------------------------------------------------------
    def refresh_menus(self):
        """Keeps the file menus in step with what is on disk."""
        set_name = self.pattern_list()[self.comp.par.Pattern.menuIndex][0]
        az = self.info['sets'][set_name]['az10']
        no = [q for q, _ in NOTCH if metrics.sample_sizes(self.notch_file(set_name, q))]
        if (set_name, tuple(no)) == self.lists:
            return
        self.lists = (set_name, tuple(no))
        a, b = self.comp.par.Az10clip, self.comp.par.Notchclip
        old_a, old_b = a.eval(), b.eval()
        set_menu(a, az, [x[:-4].replace('az10_%s_' % set_name, '').replace('_q', ', quality ') for x in az])
        set_menu(b, no or ['none'], [q.capitalize() for q in no] or ['Not made yet: turn on Make NotchLC'])
        suffix = '_'.join(old_a.split('_')[2:]) if old_a else ''
        a.val = next((x for x in az if x.endswith(suffix) and suffix), next((x for x in az if x.endswith('422_q10.mov')), az[0]))
        b.val = old_b if old_b in no else 'optimal' if 'optimal' in no else (no or ['none'])[0]

    def update_view(self):
        self.refresh_menus()
        p = self.comp.par
        set_name, i, _ = self.pattern_list()[p.Pattern.menuIndex]
        want = (set_name, i, int(p.Phase.eval()), p.Az10clip.eval(), p.Notchclip.eval())
        if want == self.shown or not hasattr(self.node('az10').par, 'File'):
            return
        s = self.info['sets'][set_name]
        frame = i * self.info['phases'] + min(self.info['phases'], max(1, want[2])) - 1
        az, no, master = self.node('az10'), self.node('notchlc'), self.node('master')
        self.setup_az10_index(az)
        self.setup_movie_index(no)
        self.setup_movie_index(master)
        self.setp(master, '%s/%s' % (self.clips, s['master']), 'file')
        self.setp(az, '%s/%s' % (self.clips, want[3]), 'File')
        self.setp(no, self.notch_file(set_name, want[4]) if want[4] != 'none' else '', 'file')
        for n, name in ((az, 'Index'), (no, 'index'), (master, 'index')):
            self.setp(n, frame, name)
        self.shown = want

    # --- waiting for an exact picture ----------------------------------------
    def fetch_picture(self, node, set_name, frame, masters_low):
        """Yields until the node shows `frame`, then returns it top row first."""
        last = None
        for attempt in range(300):
            yield
            got = node.numpyArray()
            if got is None:
                continue
            up, flipped = metrics.upright(got, masters_low[frame])
            if up is None:
                continue
            low = metrics.lowres(up)
            if last is not None and not np.array_equal(low, last):
                last = low
                continue
            last = low
            errors = [float(np.mean((low - m) ** 2)) for m in masters_low]
            best, group = int(np.argmin(errors)), self.info['phases']
            # The two phases of a slow ramp are nearly the same picture, so
            # after a few frames the right pattern is proof enough.
            if best == frame or (best // group == frame // group and attempt > 8):
                return up
        raise Stop('%s never showed picture %d of the %s set. %s' % (node.path, frame, set_name, node.errors()))

    def masters(self, set_name):
        folder = os.path.join(self.clips, self.info['sets'][set_name]['master'])
        files = [metrics.read_tiff(os.path.join(folder, f)) for f in sorted(os.listdir(folder)) if f.endswith('.tif')]
        thumbs = [np.asarray(m[8::16, 8::16], dtype=np.float32) / 65535 for m in files]
        return files, [t[..., :3] * t[..., 3:] if t.shape[2] == 4 else t for t in thumbs]

    # --- this computer --------------------------------------------------------
    def machine(self):
        """What this computer is, for the report."""
        out = {'computer': computer_name(), 'cpu': platform.processor(), 'threads': os.cpu_count(), 'ram_gb': None, 'windows': platform.platform(),
               'touchdesigner': str(td.app.build), 'gpu': self.gpu_name(), 'gpu_mb': (self.gpu_memory() or [0, 0])[1], 'mains': None,
               'date': time.strftime('%Y-%m-%d %H:%M'), 'displays': system.displays()}
        try:
            import ctypes
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0') as key:
                out['cpu'] = winreg.QueryValueEx(key, 'ProcessorNameString')[0].strip()
            m = (ctypes.c_uint64 * 8)()
            ctypes.cast(m, ctypes.POINTER(ctypes.c_uint32))[0] = 64
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(m):
                out['ram_gb'] = round(m[1] / 2 ** 30)
            p = (ctypes.c_uint8 * 12)()
            if ctypes.windll.kernel32.GetSystemPowerStatus(p) and p[0] in (0, 1):
                out['mains'] = bool(p[0])
        except Exception:
            pass
        return out

    def checked(self, start):
        """Runs a job after looking for what would make its results useless."""
        me = self.machine()
        self.log('Computer: ' + json.dumps(me))
        for d in me['displays']:
            if system.problem(d['hz']):
                self.log('Display %s%s: %s' % (d['name'], ' (TouchDesigner is on it)' if d['here'] else '', system.problem(d['hz'])))
        if not self.gpu_memory():
            raise Stop('No NVIDIA graphics card or driver was found. The AZ10 plugin needs one.')
        fresh = self.info is None
        if fresh:
            self.info = {'width': 3840, 'height': 2160}
        try:
            yield from self.check_size()
        finally:
            if fresh:
                self.info = None
        if fresh:
            yield from self.make_clips()
            self.show_clips()
        if start != self.job_notchlc:
            yield from self.job_notchlc()  # only makes what is missing
        me['busy'] = yield from self.measure_busy()
        self.log('Before the tests: ' + json.dumps(me['busy']))
        with open(self.results + '/machine.json', 'w') as f:
            json.dump(me, f, indent=1)
        yield from start()

    def check_size(self):
        box = self.comp.create(td.baseCOMP, 'size_check')
        try:
            c = box.create(td.constantTOP, 'size')
            for value, name in (('custom', 'outputresolution'), (self.info['width'], 'resolutionw'), (self.info['height'], 'resolutionh')):
                self.setp(c, value, name)
            c.cook(force=True)
            yield
            c.cook(force=True)
            if c.width < self.info['width']:
                raise Stop('TouchDesigner limits pictures to %d x %d here, probably because of its license. The clips are %d x %d.' % (c.width, c.height, self.info['width'], self.info['height']))
        finally:
            box.destroy()

    def make_clips(self):
        """Draws the test pictures and makes the AZ10 clips, the first time only."""
        if shutil.disk_usage(self.folder).free < 8e9:
            raise Stop('The test clips need about 6 GB. Free at least 8 GB on this drive.')
        self.log('Making the test clips')
        exe = os.path.join(self.folder, 'tools', 'make_clips.exe')
        try:
            run = subprocess.Popen([exe, '--out', self.clips], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        except OSError as e:
            self.log(str(e))
            raise Stop('Windows did not start tools/make_clips.exe. Check that it is there and not blocked.')
        begin = time.time()
        try:
            while run.poll() is None:
                self.status('Making the test clips, the first time only: %d s' % (time.time() - begin))
                yield
        finally:
            if run.poll() is None:
                run.kill()
        if run.returncode or not self.load():
            raise Stop('Could not make the test clips. Check that the drive has 8 GB free.')
        self.log('Made the test clips in %d s' % (time.time() - begin))

    def measure_busy(self):
        """What the rest of the computer uses while TouchDesigner has nothing to do."""
        self.status('Checking how busy this computer is')
        yield from self.rest_viewer()
        path = self.results + '/nvidia.csv'
        with open(path, 'w') as log:
            smi = self.ask_driver(log)
            try:
                begin, own, whole = time.perf_counter(), time.process_time(), system.processor_seconds()
                while time.perf_counter() - begin < 4:
                    yield
                seconds, own, end = time.perf_counter() - begin, time.process_time() - own, system.processor_seconds()
            finally:
                if smi:
                    smi.terminate()
        others = None if whole is None or end is None else max(0., (end - whole - own) / seconds)
        gpu = read_driver(path)
        return {'others_cores': others, 'others_percent': None if others is None else 100 * others / os.cpu_count(), 'gpu_percent': gpu[0], 'gpu_mb': gpu[1]}

    def job_all(self):
        yield from self.job_memory()
        yield from self.job_speed()
        yield from self.job_quality()

    # --- job: encode NotchLC with TouchDesigner's own encoder ----------------
    def job_notchlc(self):
        box = self.comp.create(td.baseCOMP, 'encoding')
        box.nodeX, box.nodeY = 0, -600
        try:
            source = self.make_movie(box, 'source', 0, 0)
            self.setup_movie_index(source)
            for set_name in self.set_names():
                s = self.info['sets'][set_name]
                total = len(s['patterns']) * self.info['phases']
                _, lows = self.masters(set_name)
                self.setp(source, '%s/%s' % (self.clips, s['master']), 'file')
                for quality, value in NOTCH:
                    path = self.notch_file(set_name, quality)
                    if len(metrics.sample_sizes(path)) == total:
                        continue
                    yield from self.encode(box, source, path, value, total, set_name == 'alpha',
                                           lambda i, a=set_name, b=lows: self.fetch_picture(source, a, i, b), 'Index',
                                           'Making NotchLC %s, %s' % (quality, set_name))
            speed = self.info.get('speed')
            path = self.clips + '/notchlc_speed_optimal.mov'
            pictures = min(SPEED_PICTURES, speed['frames']) if speed else 0
            if speed and len(metrics.sample_sizes(path)) != pictures:
                player = self.make_az10(box, 'speed_source', 0, -150)
                yield from self.ready_az10(player)
                self.setup_az10_index(player)
                self.setp(player, '%s/%s' % (self.clips, speed['az10']), 'File')
                for _ in range(30):
                    yield
                def wait(i):
                    yield
                    yield
                yield from self.encode(box, player, path, 0.862, pictures, False, wait, 'Index', 'Making the NotchLC speed clip, TouchDesigner will stutter')
        finally:
            box.destroy()
        self.lists = None
        self.log('Finished: all NotchLC clips are ready')
        self.status('Finished: NotchLC clips are ready')

    @staticmethod
    def size_of(path):
        try:
            return os.stat(path).st_size
        except OSError:
            return 0

    def encode(self, box, source, path, quality, total, alpha, wait, index_name, label):
        """Writes one movie a picture at a time, so none can be skipped."""
        index = getattr(source.par, index_name, None)
        index = index if index is not None else source.par.index
        for kind in ('stopframemovie', 'movie'):
            if os.path.exists(path):
                os.remove(path)
            out = box.create(td.moviefileoutTOP, 'writer')
            out.nodeX = 250
            out.inputConnectors[0].connect(source)
            for value, name in ((kind, 'type'), ('notchlc', 'videocodec'), (quality, 'quality'), (60, 'fps'), (path, 'file'), (0, 'uniquesuff'), (1, 'stallforopen')):
                self.setp(out, value, name)
            yield
            pixel = getattr(out.par, 'moviepixelformat', None)
            if pixel is not None:
                names = list(pixel.menuNames)
                if 'pixelformats' not in self.missing:
                    self.missing.add('pixelformats')
                    self.log('NotchLC pixel formats offered: %s' % names)
                choose = [n for n in names if (n.startswith('rgba') if alpha else n == 'rgb')] or [n for n in names if n.startswith('rgba')]
                if choose:
                    pixel.val = choose[0]
            index.val = 0
            yield from wait(0)
            self.setp(out, 1, 'pause')
            self.setp(out, 1, 'record')
            for _ in range(5):
                yield
            for i in range(total):
                self.status('%s: %d of %d' % (label, i + 1, total))
                index.val = i
                yield from wait(i)
                out.cook(force=True)
                before = self.size_of(path)
                self.pulse(out, 'addframe')
                # Large pictures take the encoder a while. Sending the next one
                # early can crash TouchDesigner, so wait until this one is on disk.
                for tries in range(150):
                    yield
                    if self.size_of(path) > before and tries:
                        break
            self.setp(out, 0, 'record')
            for _ in range(30):
                yield
            problem = (str(out.errors()) + ' ' + str(out.warnings())).strip()
            out.destroy()
            for _ in range(10):
                yield
            made = len(metrics.sample_sizes(path))
            size = os.path.getsize(path) / 1e6 if os.path.exists(path) else 0
            self.log('%s as %s: %d of %d pictures, %.1f MB. %s' % (os.path.basename(path), kind, made, total, size, problem))
            if made == total:
                return
        raise Stop('TouchDesigner wrote %d of %d pictures to %s. %s' % (made, total, os.path.basename(path), problem))

    # --- job: picture quality ------------------------------------------------
    def job_quality(self):
        rows, crops, formats = [], {}, {}
        az, no = self.node('az10'), self.node('notchlc')
        yield from self.ready_az10(az)
        self.setup_az10_index(az)
        self.setup_movie_index(no)
        self.shown = None
        flips = set()
        work = []
        for set_name in self.set_names():
            for f in self.info['sets'][set_name]['az10']:
                work.append((set_name, 'AZ10', f[:-4].replace('az10_%s_' % set_name, ''), az, 'File', 'Index', self.clips + '/' + f))
            for quality, _ in NOTCH:
                path = self.notch_file(set_name, quality)
                if metrics.sample_sizes(path):
                    work.append((set_name, 'NotchLC', quality, no, 'file', 'index', path))
        if not any(w[1] == 'NotchLC' for w in work):
            raise Stop('There are no NotchLC clips yet. Turn on Make NotchLC first.')
        started = time.time()
        for n, (set_name, codec, variant, node, file_par, index_par, path) in enumerate(work):
            masters, lows = self.masters(set_name)
            sizes = metrics.sample_sizes(path)
            getattr(node.par, index_par).val = 0
            getattr(node.par, file_par).val = path
            for _ in range(5):
                yield
            for i, pattern in enumerate(self.info['sets'][set_name]['patterns']):
                self.status('Measuring %s %s: %s (clip %d of %d)' % (codec, variant, pattern['title'], n + 1, len(work)))
                parts = []
                for phase in range(self.info['phases']):
                    frame = i * self.info['phases'] + phase
                    getattr(node.par, index_par).val = frame
                    got = yield from self.fetch_picture(node, set_name, frame, lows)
                    parts.append(metrics.measure(got, masters[frame], pattern['key']))
                    if phase == 0 and variant in ('422_q10', '444_q10', 'optimal', 'best'):
                        crops['%s|%s|%s' % (pattern['key'], codec, variant)] = metrics.crops(got, masters[frame], pattern['key'])[:2]
                        if pattern['key'] + '|Master|' not in crops:
                            full = np.asarray(masters[frame], dtype=np.float32) / 65535
                            normal, stretched, gain = metrics.crops(full, masters[frame], pattern['key'])
                            crops[pattern['key'] + '|Master|'] = (normal, stretched)
                            crops[pattern['key'] + '|gain|'] = gain
                    yield
                row = {k: float(np.mean([p[k] for p in parts])) for k in parts[0]}
                first = i * self.info['phases']
                formats['%s %s' % (codec, set_name)] = str(node.pixelFormat)
                row.update(set=set_name, codec=codec, variant=variant, key=pattern['key'],
                           bytes=float(np.mean(sizes[first:first + self.info['phases']])) if len(sizes) > first else 0)
                rows.append(row)
        data = {'info': self.info, 'rows': rows, 'build': str(td.app.build), 'date': time.strftime('%Y-%m-%d %H:%M'),
                'formats': formats}
        with open(self.results + '/quality.json', 'w') as f:
            json.dump(data, f, indent=1)
        self.crops = crops
        report.save_crops(self.results, crops)
        self.log('Pixel formats read: %s' % formats)
        self.log('Measured %d clips in %.0f s' % (len(work), time.time() - started))
        self.finish_report()

    def speed_files(self):
        speed = self.info.get('speed')
        files = {'AZ10 4:2:2': self.clips + '/' + speed['az10'] if speed else '', 'AZ10 4:4:4': self.clips + '/az10_speed_444_q10.mov',
                 'NotchLC': self.clips + '/notchlc_speed_optimal.mov'}
        if not speed or not metrics.sample_sizes(files['NotchLC']):
            raise Stop('The NotchLC speed clip is missing. Turn on Make NotchLC first.')
        return files

    def make_444(self, path):
        """Makes the 4:4:4 speed clip with the clip maker, the first time only."""
        if metrics.sample_sizes(path):
            return
        self.log('Making the AZ10 4:4:4 speed clip')
        exe = os.path.join(self.folder, 'tools', 'make_clips.exe')
        run = subprocess.Popen([exe, '--out', self.clips, '--size', '%dx%d' % (self.info['width'], self.info['height']), '--speed-444'],
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        begin = time.time()
        try:
            while run.poll() is None:
                self.status('Making the AZ10 4:4:4 speed clip, about a minute: %d s' % (time.time() - begin))
                yield
        finally:
            if run.poll() is None:
                run.kill()
        if not metrics.sample_sizes(path):
            raise Stop('Could not make the AZ10 4:4:4 speed clip. Check that the disk has 3 GB free.')

    def rest_viewer(self):
        """The viewer's clips would take memory from the players being tested."""
        for name, par in (('master', 'file'), ('az10', 'File'), ('notchlc', 'file')):
            if hasattr(self.node(name).par, par):
                getattr(self.node(name).par, par).val = ''
        for _ in range(60):
            yield

    # --- job: memory kept after players are deleted ---------------------------
    def job_memory(self):
        files = self.speed_files()
        if not self.gpu_memory():
            raise Stop('nvidia-smi is not available, so GPU memory cannot be read.')
        yield from self.rest_viewer()
        def settle(seconds):
            end = time.perf_counter() + seconds
            while time.perf_counter() < end:
                yield
        speed, out = self.info['speed'], []
        # The first round of each fills TouchDesigner's own caches, so what
        # counts is whether memory keeps climbing after that.
        for name, codec, clear in (('NotchLC', 'NotchLC', False), ('AZ10', 'AZ10 4:2:2', False), ('AZ10, file cleared first', 'AZ10 4:2:2', True)):
            yield from settle(2)
            used = [self.gpu_memory()[0]]
            playing = []
            for i in range(6):
                self.status('Memory test: %s, round %d of 6' % (name, i + 1))
                box, players, code, mix = yield from self.wall(codec, files[codec], 2, speed)
                try:
                    end = time.perf_counter() + 3
                    while time.perf_counter() < end:
                        mix.cook()
                        self.read_codes(code)
                        yield
                    playing.append(self.gpu_memory()[0])
                    if clear:
                        for p in players:
                            p.par.File.val = ''
                        end = time.perf_counter() + 1
                        while time.perf_counter() < end:
                            mix.cook()
                            yield
                finally:
                    box.destroy()
                yield from settle(2.5)
                used.append(self.gpu_memory()[0])
            row = {'name': name, 'players': 2, 'used': used, 'playing': playing, 'kept_each': (used[-1] - used[1]) / 10}
            self.log('Memory: ' + json.dumps(row))
            out.append(row)
        with open(self.results + '/memory.json', 'w') as f:
            json.dump(out, f, indent=1)
        self.finish_report()

    # --- job: what holds TouchDesigner up when it skips a frame ----------------
    def job_hitch(self):
        files = self.speed_files()
        speed, layers, rounds = self.info['speed'], 3, 4
        old = os.path.join(self.folder, 'Plugins', 'AZ10MovieInTOP_previous.dll').replace('\\', '/')
        yield from self.rest_viewer()
        who = [('No movie', '', '', None), ('NotchLC', 'NotchLC', files['NotchLC'], None), ('AZ10 4:2:2', 'AZ10 4:2:2', files['AZ10 4:2:2'], None)]
        if os.path.exists(old):
            who.append(('AZ10 4:2:2, previous plugin', 'AZ10 previous', files['AZ10 4:2:2'], old))
        plan = []
        for n in range(rounds):  # every case in every round, in a new order
            part = [(w, asked) for w in who for asked in (False, True)]
            random.Random(n + 1).shuffle(part)
            plan += part
        # Python's own clean-up can pause TouchDesigner too, so time it.
        pauses, began = [], [0.]
        def watch(phase, _):
            if phase == 'start':
                began[0] = time.perf_counter()
            else:
                pauses.append((began[0], time.perf_counter() - began[0]))
        gc.callbacks.append(watch)
        out = {'layers': layers, 'runs': [], 'rate': float(td.project.cookRate)}
        smi = box = None
        try:
            for number, ((name, codec, path, plugin), asked) in enumerate(plan):
                self.status('Hitch test %d of %d: %s%s' % (number + 1, len(plan), name, ', driver asked' if asked else ''))
                box, players, code, mix = yield from self.wall(codec, path, layers, speed, plugin)
                clip = dict(speed, frames=len(metrics.sample_sizes(path))) if codec else speed
                self.start_players(codec, players, clip)
                end = time.perf_counter() + 3.5
                while time.perf_counter() < end:
                    mix.cook(force=True)
                    self.read_codes(code)
                    yield
                log = open(self.results + '/nvidia.csv', 'w')
                smi = self.ask_driver(log) if asked else None
                rows, frame, last = [], td.absTime.frame, None
                del pauses[:]
                end = time.perf_counter() + 8
                while time.perf_counter() < end:
                    a = time.perf_counter()
                    step, frame = int(round(td.absTime.frame - frame)), td.absTime.frame
                    if last:  # finish the row of the frame before this one
                        start, cooked, read, node, worst = last
                        rows.append([step, (a - start) * 1000, (cooked - start) * 1000, (read - cooked) * 1000, (self.frame_end - read) * 1000, (a - self.frame_end) * 1000, node, worst,
                                     sum(d for t, d in pauses if t >= start) * 1000, start])
                        del pauses[:]
                    mix.cook(force=True)
                    b = time.perf_counter()
                    self.read_codes(code)
                    c = time.perf_counter()
                    times = [p.cpuCookTime for p in players]
                    last = (a, b, c, sum(times), max(times))
                    yield
                if smi:
                    smi.terminate()
                    smi = None
                log.close()
                box.destroy()
                box = None
                r = np.array(rows[1:])
                usual = np.median(r, 0)
                part = ('players and mix', 'reading the test code back', 'the rest of TouchDesigner', 'between frames')
                # The clock jumps on the frame after the delay, so look at the slowest of the few before it.
                late = np.array([r[max(0, i - 2) + int(np.argmax(r[max(0, i - 2):i + 1, 1]))] for i in np.flatnonzero(r[:, 0] > 1)]).reshape(-1, r.shape[1])
                run = {'name': name, 'asked': asked, 'round': number // (len(who) * 2) + 1, 'frames': len(r), 'skipped': int((r[:, 0] - 1).clip(0).sum()), 'longest_ms': float(r[:, 1].max()),
                       'began': round(float(r[0, 9]), 3), 'usual_ms': [round(float(x), 3) for x in usual[2:6]], 'node_ms': float(r[:, 6].mean()), 'node_max_ms': float(r[:, 7].max()),
                       'work_ms': float((r[:, 1] - r[:, 5]).mean()), 'work_max_ms': float((r[:, 1] - r[:, 5]).max()),
                       'late': [{'at': round(float(x[9] - r[0, 9]), 3), 'gap_ms': round(float(x[1]), 2), 'parts_ms': [round(float(v), 2) for v in x[2:6]], 'node_ms': round(float(x[7]), 2), 'python_ms': round(float(x[8]), 2),
                                 'cause': part[int(np.argmax(x[2:6] - usual[2:6]))]} for x in late[:60]]}
                out['runs'].append(run)
                self.log('Hitch: ' + json.dumps({k: v for k, v in run.items() if k != 'late'}) + ' ' + ', '.join('%s %d' % (p, sum(x['cause'] == p for x in run['late'])) for p in part))
                with open(self.results + '/hitch.json', 'w') as f:
                    json.dump(out, f, indent=1)
                for _ in range(60):
                    yield
        finally:
            gc.callbacks.remove(watch)
            if smi:
                smi.terminate()
            if box:
                box.destroy()
        self.finish_report()

    # --- job: playback speed ---------------------------------------------------
    def job_speed(self):
        speed = self.info.get('speed')
        files = self.speed_files()
        yield from self.make_444(files['AZ10 4:4:4'])
        out = {'runs': [], 'scrub': [], 'pictures': {}, 'mbps': {}, 'width': self.info['width'], 'height': self.info['height'],
               'gpu': self.gpu_name(), 'build': str(td.app.build), 'rate': float(td.project.cookRate)}
        for codec, path in files.items():
            sizes = metrics.sample_sizes(path)
            out['mbps'][codec] = sum(sizes) / len(sizes) * 60 / 1e6
            out['pictures'][codec] = len(sizes)
        out['notes'] = []
        # Every run is saved. If TouchDesigner closes, the next start goes on
        # from there. A new plugin or new clips start over.
        progress = self.results + '/speed_progress.json'
        stamp = [[os.path.basename(f), os.path.getsize(f), int(os.path.getmtime(f))] for f in [self.comp.par.Plugin.eval(), *files.values()] if os.path.exists(f)]
        # Alternate the codecs, so heat and clock changes touch both alike.
        alive = {codec: True for codec in files}
        try:
            with open(progress) as f:
                old = json.load(f)
        except (OSError, ValueError):
            old = {}
        if old.get('stamp') == stamp:
            out['runs'], out['notes'] = old['runs'], old['notes']
            for run in out['runs']:
                alive[run['codec']] &= run['smooth'] > 50
            for codec, layers in old.get('ended', []):
                alive[codec] = False
            if old.get('running'):
                codec, layers = old['running']
                alive[codec] = False
                out['notes'].append('TouchDesigner closed while %s was running %d layers. %s was not tested further.' % (codec, layers, codec))
            self.log('Going on with the speed test after %d finished runs' % len(out['runs']))
        ended = old.get('ended', []) if old.get('stamp') == stamp else []
        if old.get('stamp') == stamp and old.get('running'):
            ended.append(old['running'])
        def save(running=None):
            with open(progress + '.new', 'w') as f:
                json.dump({'stamp': stamp, 'runs': out['runs'], 'notes': out['notes'], 'ended': ended, 'running': running}, f)
            os.replace(progress + '.new', progress)
        yield from self.rest_viewer()
        done = {(r['codec'], r['layers']) for r in out['runs']}
        each = {codec: 0. for codec in files}
        for layers in LAYERS:
            turn = LAYERS.index(layers) % len(files)
            for codec in [*files][turn:] + [*files][:turn]:
                if not alive[codec] or (codec, layers) in done:
                    continue
                for _ in range(90):  # the last run's memory takes a moment to come back
                    yield
                now = self.gpu_memory()
                if now:
                    self.log('Memory before %d x %s: %s' % (layers, codec, now))
                    # Close to full, Windows moves pictures out of the GPU or TouchDesigner closes.
                    need = now[0] + each[codec] * layers
                    if each[codec] and need > now[1] - 600:
                        out['notes'].append('%s stopped before %d layers, which need about %.1f GB of the %.1f GB of GPU memory.' % (codec, layers, need / 1000, now[1] / 1000))
                        self.log(out['notes'][-1])
                        ended.append([codec, layers])
                        alive[codec] = False
                        save()
                        continue
                save([codec, layers])
                try:
                    # TouchDesigner sometimes skips frames for reasons outside the player,
                    # and that would count against whichever one is playing. A player that
                    # is too slow skips every time, so up to three tries keep it fair.
                    run, skips = None, []
                    while not skips or (skips[-1] and len(skips) < 3):
                        again = yield from self.play(codec, files[codec], layers, dict(speed, frames=out['pictures'][codec]))
                        skips.append(again['td_skipped'])
                        if run is None or again['smooth'] > run['smooth']:
                            run = again
                    run['tries'] = skips
                except BaseException:  # stopped by hand or by an error, so TouchDesigner did not close
                    save()
                    raise
                out['runs'].append(run)
                save()
                if now and run['gpu_mb']:
                    each[codec] = max(each[codec], (run['gpu_mb'] - now[0]) / layers)
                alive[codec] = run['smooth'] > 50
        for codec in files:
            out['scrub'].append((yield from self.scrub(codec, files[codec], dict(speed, frames=out['pictures'][codec]))))
        with open(self.results + '/speed.json', 'w') as f:
            json.dump(out, f, indent=1)
        os.remove(progress)
        self.finish_report()

    def gpu_memory(self):
        """GPU memory in use and in total, and Windows memory still free, in MB."""
        try:
            r = subprocess.run(['nvidia-smi', '--query-gpu=memory.used,memory.total', '--format=csv,noheader,nounits'], capture_output=True, text=True, timeout=10,
                               creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            now = [float(x) for x in r.stdout.splitlines()[0].split(',')]
        except Exception:
            return None
        try:
            import ctypes
            m = (ctypes.c_uint64 * 8)()
            ctypes.cast(m, ctypes.POINTER(ctypes.c_uint32))[0] = 64
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(m):
                now += [m[2] // 1000000, m[4] // 1000000]  # memory, and memory with the page file
        except Exception:
            pass
        return now

    def gpu_name(self):
        try:
            r = subprocess.run(['nvidia-smi', '--query-gpu=name,driver_version', '--format=csv,noheader'], capture_output=True, text=True, timeout=10,
                               creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            return r.stdout.strip()
        except Exception:
            return 'unknown GPU'

    def wall(self, codec, path, layers, speed, plugin=None):
        """Players, a barcode reader and a mix that draws every layer.
        Without a codec the players are still pictures of the same size."""
        box = self.comp.create(td.baseCOMP, 'speed_test')
        box.nodeX, box.nodeY = 200, -600
        players = []
        for i in range(layers):
            if codec.startswith('AZ10'):
                p = self.make_az10(box, 'p%d' % i, 0, -150 * i, plugin)
            elif codec:
                p = self.make_movie(box, 'p%d' % i, 0, -150 * i)
            else:
                p = box.create(td.constantTOP, 'p%d' % i)
                p.nodeX, p.nodeY = 0, -150 * i
                for value, name in (('custom', 'outputresolution'), (self.info['width'], 'resolutionw'), (self.info['height'], 'resolutionh'), ('rgba16fixed', 'format')):
                    self.setp(p, value, name)
            players.append(p)
        def shader(name, text, w, h, form):
            dat = box.create(td.textDAT, name + '_code')
            dat.text = text
            dat.nodeX, dat.nodeY = 300, -150 if name == 'mix' else 0
            g = box.create(td.glslmultiTOP, name)
            g.nodeX, g.nodeY = 500, -150 if name == 'mix' else 0
            for i, p in enumerate(players):
                g.inputConnectors[i].connect(p)
            self.setp(g, dat.name, 'pixeldat')
            self.setp(g, 'custom', 'outputresolution')
            self.setp(g, w, 'resolutionw')
            self.setp(g, h, 'resolutionh')
            self.setp(g, form, 'format')
            return g
        code = shader('barcode', _barcode_shader(layers), 16, layers, 'rgba32float')
        mix = shader('mix', _mix_shader(layers), 1920, 1080, 'rgba8fixed')
        self.setp(code, 'uBlock', 'vec0name')
        self.setp(code, speed['block'] / self.info['width'], 'vec0valuex')
        self.setp(code, speed['block'] / self.info['height'], 'vec0valuey')
        if codec.startswith('AZ10'):
            for p in players:
                yield from self.ready_az10(p)
        for p in players if codec else []:
            self.setp(p, path, 'File' if codec.startswith('AZ10') else 'file')
        return box, players, code, mix

    def read_codes(self, code):
        a = code.numpyArray(delayed=True)
        if a is None:
            return None
        out = []
        for row in np.asarray(a)[:, :, 1]:
            # The first two blocks are white and black. Without them there is no picture yet.
            if row[0] < .8 or row[1] > .2:
                out.append(None)
                continue
            n = 0
            for bit in range(14):
                n |= int(row[15 - bit] > .5) << bit
            out.append(n)
        return out

    def start_players(self, codec, players, speed):
        """All layers play, each from its own place in the clip."""
        for i, p in enumerate(players if codec else []):
            at = i * speed['frames'] // len(players)
            if codec.startswith('AZ10'):
                self.setp(p, 'sequential', 'Playmode')
                self.setp(p, 1, 'Play')
                self.setp(p, at, 'Cuepoint')
                self.pulse(p, 'Cuepulse')
            else:
                self.setp(p, 'sequential', 'playmode')
                self.setp(p, 1, 'play')
                self.setp(p, 'frames', 'cuepointunit')
                self.setp(p, at, 'cuepoint')
                self.pulse(p, 'cuepulse')

    def ask_driver(self, log):
        """The NVIDIA driver's own figures, four times a second."""
        try:
            return subprocess.Popen(['nvidia-smi', '--query-gpu=utilization.gpu,memory.used,power.draw,clocks.gr', '--format=csv,noheader,nounits', '-lms', '250'],
                                    stdout=log, stderr=subprocess.DEVNULL, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        except Exception as e:
            self.log('nvidia-smi is not available: %s' % e)

    def play(self, codec, path, layers, speed, seconds=8.0):
        self.status('Speed test: %d x %s' % (layers, codec))
        box, players, code, mix = yield from self.wall(codec, path, layers, speed)
        smi = None
        try:
            self.start_players(codec, players, speed)
            warm = time.perf_counter() + 4
            while time.perf_counter() < warm:
                mix.cook()
                self.read_codes(code)
                yield
            whole = system.processor_seconds()
            begin, cpu, frame = time.perf_counter(), time.process_time(), td.absTime.frame
            cooks, skipped, right, wrong, blank, worst, last_t, history, own, work = 0, 0, 0, 0, 0, 0., begin, [], [], []
            before, due, calm, late = None, 0, 0, 0
            while time.perf_counter() - begin < seconds:
                started = time.perf_counter()
                if cooks:  # how long TouchDesigner worked on the frame before this one
                    work.append((self.frame_end - before_start) * 1000)
                before_start = started
                mix.cook()
                spent = (time.perf_counter() - started) * 1000
                now = self.read_codes(code)
                t, f = time.perf_counter(), td.absTime.frame
                step = int(round(f - frame))
                frame = f
                if cooks:
                    skipped += max(0, step - 1)
                    worst = max(worst, (t - last_t) * 1000)
                last_t = t
                cooks += 1
                # TouchDesigner now and then still gives the time of an older cook. The
                # players cook inside mix.cook(), so they cannot have taken longer than it.
                node = sum(p.cpuCookTime for p in players)
                if node <= spent + .1:
                    own.append(node)
                history.append(step)
                # A delayed read returns the previous cook's picture, so each
                # change is compared with the timeline step before this one.
                # Every timeline frame is due a picture in every layer, so a frame
                # TouchDesigner skips counts against the player as well.
                if len(history) > 2:
                    due += layers * history[-2]
                    # Pictures that are late although TouchDesigner kept time are the
                    # player's doing alone.
                    steady = len(history) > 6 and all(s == 1 for s in history[-6:])
                    if steady:
                        calm += layers
                        late += layers if now is None else sum(x is None for x in now) if before is None else sum(x is None or (x - b) % speed['frames'] != 1 for b, x in zip(before, now))
                    if now is None or any(x is None for x in now):
                        blank += layers
                    elif before is not None:
                        for a, b in zip(before, now):
                            if (b - a) % speed['frames'] == history[-2]:
                                right += 1 if history[-2] else 0
                            else:
                                wrong += 1
                before = now if now and not any(x is None for x in now) else None
                yield
            wall = time.perf_counter() - begin
            cores, end = (time.process_time() - cpu) / wall, system.processor_seconds()
            others = None if whole is None or end is None else max(0., (end - whole) / wall - cores)
            # The driver is only asked now. Its answers can hold up drawing for a
            # moment, which used to show as skipped frames in the figures above.
            with open(self.results + '/nvidia.csv', 'w') as log:
                smi = self.ask_driver(log)
                end = time.perf_counter() + 3.5
                while time.perf_counter() < end:
                    mix.cook()
                    self.read_codes(code)
                    yield
                if smi:
                    smi.terminate()
                    smi = None
            gpu = read_driver(self.results + '/nvidia.csv')
            run = {'codec': codec, 'layers': layers, 'fps': cooks / wall, 'td_skipped': skipped, 'smooth': 100. * right / max(1, due), 'late': 100. * late / calm if calm else None,
                   'wrong': wrong, 'blank': blank, 'longest_ms': worst, 'cook_ms': float(np.mean(own or [spent])), 'cook_max_ms': float(np.max(own or [spent])), 'frame_ms': float(np.mean(work)), 'frame_max_ms': float(np.max(work)), 'cores': cores, 'others': others,
                   'gpu': gpu[0], 'gpu_mb': gpu[1], 'watts': gpu[2], 'clock': gpu[3]}
            self.log('Speed: ' + json.dumps(run))
            return run
        finally:
            if smi:
                smi.terminate()
            box.destroy()

    def scrub(self, codec, path, speed, jumps=60):
        self.status('Random access: ' + codec)
        box, players, code, mix = yield from self.wall(codec, path, 1, speed)
        try:
            p = players[0]
            if codec.startswith('AZ10'):
                self.setp(p, 'index', 'Playmode')
                self.setp(p, 0, 'Waitforframe')
            else:
                self.setup_movie_index(p)
            for _ in range(120):
                mix.cook()
                self.read_codes(code)
                yield
            random.seed(47)
            waits, hitch = [], 0.
            for _ in range(jumps):
                target = random.randrange(speed['frames'])
                (p.par.Index if codec.startswith('AZ10') else p.par.index).val = target
                start, last = time.perf_counter(), time.perf_counter()
                for tries in range(240):
                    mix.cook()
                    now = self.read_codes(code)
                    if now and now[0] == target:
                        break
                    yield
                    t = time.perf_counter()
                    hitch, last = max(hitch, (t - last) * 1000), t
                waits.append((time.perf_counter() - start) * 1000)
                for _ in range(3):
                    mix.cook()
                    self.read_codes(code)
                    yield
            run = {'codec': codec, 'typical_ms': float(np.median(waits)), 'slow_ms': float(np.percentile(waits, 95)), 'longest_frame_ms': hitch}
            self.log('Random access: ' + json.dumps(run))
            return run
        finally:
            box.destroy()

    # --- results ----------------------------------------------------------------
    def finish_report(self):
        path = report.write(self.results)
        self.log('Report: ' + path)
        report.write_computers(os.path.dirname(self.results))
        report.write_share(self.results)
        self.status('Finished: turn on Open Report')

    def show_clips(self):
        p, pats = self.comp.par, self.pattern_list()
        set_menu(p.Pattern, [x[2]['key'] for x in pats], [x[2]['title'] for x in pats])
        p.Pattern.menuIndex = 0

    # --- once a frame --------------------------------------------------------------
    def tick(self):
        p = self.comp.par
        if self.info is None and self.job is None:
            if self.load():
                self.show_clips()
                self.status('Ready')
            elif self.shown != 'no clips':
                self.shown = 'no clips'
                self.status('Ready. The first test makes the clips, about 6 GB')
        jobs = (('Runall', self.job_all), ('Makenotchlc', self.job_notchlc), ('Measurequality', self.job_quality), ('Measurespeed', self.job_speed), ('Memorytest', self.job_memory), ('Hitchtest', self.job_hitch))
        if self.job is None:
            for name, start in jobs:
                if getattr(p, name).eval():
                    self.log('Started ' + name)
                    self.job, self.job_name = self.checked(start), name
                    break
            else:
                for par, path in ((p.Openreport, self.results + '/report.html'), (p.Opencomputers, os.path.dirname(self.results) + '/all_computers.html')):
                    if par.eval():
                        par.val = 0
                        if par.name == 'Opencomputers':
                            report.write_computers(os.path.dirname(self.results))
                        if os.path.exists(path):
                            td.ui.viewFile(path)
                        else:
                            self.status('No report yet')
                if self.info:
                    self.update_view()
                return
        if not getattr(p, self.job_name).eval():
            self.job.close()
            self.job, self.shown = None, None
            self.status('Stopped')
            return
        try:
            next(self.job)
        except StopIteration:
            self.end_job()
        except Stop as e:
            self.log('Stopped: %s' % e)
            self.end_job()
            self.status('NOT FINISHED: ' + str(e))
        except Exception:
            self.log(traceback.format_exc())
            self.end_job()
            self.status('NOT FINISHED: something went wrong. Details are in compare_log.txt, in this computer\'s results folder')

    def end_job(self):
        setattr(self.comp.par, self.job_name, 0)
        self.job, self.shown = None, None


_kits = {}


def frame_end(comp):
    kit = _kits.get(comp.id)
    if kit:
        kit.frame_end = time.perf_counter()


def tick(comp):
    kit = _kits.get(comp.id)
    if kit is None or not kit.comp.valid:
        kit = _kits[comp.id] = Kit(comp)
    try:
        kit.tick()
    except Exception:
        text = traceback.format_exc()
        if text != getattr(kit, 'last_error', None):
            kit.last_error = text
            kit.log(text)
            kit.status('Something went wrong. Details are in compare_log.txt, in this computer\'s results folder')


def build(parent, folder, x=0, y=0):
    """Builds the component. A failure is also written to compare_log.txt."""
    try:
        return _build(parent, folder, x, y)
    except Exception:
        with open(results_folder(folder) + '/compare_log.txt', 'a', encoding='utf-8') as f:
            f.write(time.strftime('%H:%M:%S ') + 'Build failed\n' + traceback.format_exc() + '\n')
        raise


def _build(parent, folder, x, y):
    old = parent.op('az10_vs_notchlc')
    if old:
        old.destroy()
    comp = parent.create(td.baseCOMP, 'az10_vs_notchlc')
    comp.nodeX, comp.nodeY = x, y
    comp.store('az10_folder', folder)

    page = comp.appendCustomPage('Compare')
    page.appendStr('Status', label='Status')[0].readOnly = True
    set_menu(page.appendMenu('Pattern', label='Picture')[0], ['loading'], ['Loading'])
    phase = page.appendInt('Phase', label='Position')[0]
    phase.default = phase.val = phase.normMin = phase.min = 1
    phase.normMax = phase.max = 2
    phase.clampMin = phase.clampMax = True
    view = page.appendMenu('View', label='View')[0]
    set_menu(view, [v[0] for v in VIEWS], [v[1] for v in VIEWS])
    a, b = page.appendMenu('Az10clip', label='AZ10')[0], page.appendMenu('Notchclip', label='NotchLC')[0]
    set_menu(a, ['loading'], ['Loading'])
    set_menu(b, ['none'], ['None'])
    for name, label, value, low, high in (('Wipe', 'Wipe', .5, 0, 1), ('Gain', 'Gain', 20, 1, 60), ('Zoom', 'Zoom', 1, 1, 32),
                                          ('Centerx', 'Look At X', .5, 0, 1), ('Centery', 'Look At Y', .5, 0, 1)):
        q = page.appendFloat(name, label=label)[0]
        q.default = q.val = value
        q.normMin, q.normMax = low, high
    page = comp.appendCustomPage('Run')
    for name, label in (('Runall', 'Run All Tests'), ('Memorytest', 'Memory Test'), ('Measurespeed', 'Measure Speed'), ('Measurequality', 'Measure Quality'), ('Hitchtest', 'Hitch Test'), ('Makenotchlc', 'Make NotchLC'),
                        ('Openreport', 'Open Report'), ('Opencomputers', 'Open All Computers')):
        page.appendToggle(name, label=label)
    page.appendFile('Plugin', label='AZ10 Plugin')
    comp.par.Plugin = folder.replace('\\', '/') + '/Plugins/AZ10MovieInTOP.dll'

    kit = Kit(comp)
    _kits[comp.id] = kit
    kit.log('Built in TouchDesigner %s' % td.app.build)
    master = kit.make_movie(comp, 'master', 0, 0)
    az = kit.make_az10(comp, 'az10', 0, -150)
    no = kit.make_movie(comp, 'notchlc', 0, -300)
    code = comp.create(td.textDAT, 'compare_shader')
    code.text, code.nodeX, code.nodeY = SHADER, 250, 0
    g = comp.create(td.glslTOP, 'compare')
    g.nodeX, g.nodeY = 450, -150
    for i, n in enumerate((master, az, no)):
        g.inputConnectors[i].connect(n)
    kit.setp(g, code.name, 'pixeldat')
    try:
        g.seq.vec.numBlocks = 5
    except Exception as e:
        kit.log('Could not add shader values: %s' % e)
    for i, (name, *exprs) in enumerate((('uView', "parent().par.View.menuIndex"), ('uWipe', "parent().par.Wipe"), ('uGain', "parent().par.Gain"),
                                        ('uZoom', "max(1, parent().par.Zoom)"), ('uCenter', "parent().par.Centerx", "parent().par.Centery"))):
        kit.setp(g, name, 'vec%dname' % i)
        for axis, text in zip('xy', exprs):
            par = getattr(g.par, 'vec%dvalue%s' % (i, axis), None)
            if par is not None:
                par.expr = text
    out = comp.create(td.outTOP, 'out1')
    out.nodeX, out.nodeY = 650, -150
    out.inputConnectors[0].connect(g)
    comp.par.opviewer.val = './out1'
    comp.viewer = True

    loop = comp.create(td.executeDAT, 'loop')
    loop.nodeX, loop.nodeY = 0, 200
    loop.text = '''# Runs the comparison once a frame. The code is in az10_compare.py.
import sys
def onFrameStart(frame):
    folder = parent().fetch('az10_folder')
    if folder not in sys.path:
        sys.path.insert(0, folder)
    import az10_compare
    az10_compare.tick(parent())
    return

def onFrameEnd(frame):
    if 'az10_compare' in sys.modules:
        sys.modules['az10_compare'].frame_end(parent())
    return
'''
    kit.setp(loop, 1, 'framestart')
    kit.setp(loop, 1, 'frameend')
    kit.setp(loop, 1, 'active')
    comp.current = True
    return comp
