# SPDX-License-Identifier: MIT
"""Picture measurements and file reading. Needs only numpy, not TouchDesigner."""
import json
import os
import struct
import zlib

import numpy as np


def load_clips(folder):
    with open(os.path.join(folder, 'clips.json'), 'r') as f:
        return json.load(f)


def read_tiff(path):
    """Maps one of make_clips' own uncompressed 16-bit TIFFs."""
    with open(path, 'rb') as f:
        head = f.read(256)
    tags = {}
    for i in range(struct.unpack('<H', head[8:10])[0]):
        tag, kind, count, value = struct.unpack('<HHII', head[10 + i * 12:22 + i * 12])
        tags[tag] = value
    return np.memmap(path, '<u2', 'r', tags[273], (tags[257], tags[256], tags[277]))


def sample_sizes(path):
    """Bytes of every video picture in a QuickTime file, or [] if unreadable."""
    def atoms(f, start, end):
        pos = start
        while pos + 8 <= end:
            f.seek(pos)
            size, kind = struct.unpack('>I4s', f.read(8))
            body = pos + 8
            if size == 1:
                size, body = struct.unpack('>Q', f.read(8))[0], pos + 16
            elif size == 0:
                size = end - pos
            if size < 8:
                return
            yield kind, body, min(pos + size, end)
            pos += size

    def find(f, start, end, *names):
        for kind, a, b in atoms(f, start, end):
            if kind == names[0]:
                if len(names) == 1:
                    yield a, b
                else:
                    yield from find(f, a, b, *names[1:])

    try:
        total = os.path.getsize(path)
        with open(path, 'rb') as f:
            for a, b in find(f, 0, total, b'moov', b'trak', b'mdia'):
                handler = [f.seek(x) and f.read(12)[8:12] for x, y in find(f, a, b, b'hdlr')]
                if b'vide' not in handler:
                    continue
                for x, y in find(f, a, b, b'minf', b'stbl', b'stsz'):
                    f.seek(x)
                    fixed, count = struct.unpack('>III', f.read(12))[1:]
                    if fixed:
                        return [fixed] * count
                    return list(struct.unpack('>%dI' % count, f.read(4 * count)))
    except (OSError, struct.error):
        pass
    return []


def lowres(a):
    """A thumbnail of a 0..1 picture. Transparent ones as a compositor adds them."""
    a = np.asarray(a[8::16, 8::16], dtype=np.float32)
    return a[..., :3] * a[..., 3:] if a.shape[2] == 4 else a


def upright(got, master_low):
    """Returns the picture top row first, whichever way it was delivered."""
    flipped = got[::-1]
    a, b = lowres(got), lowres(flipped)
    if a.shape != master_low.shape:
        return None, False
    same = float(np.mean((a - master_low) ** 2)) <= float(np.mean((b - master_low) ** 2))
    return (got, False) if same else (flipped, True)


def _lab(rgb):
    """BT.709 display RGB, gamma 2.4, to CIE Lab."""
    lin = np.clip(rgb, 0, 1) ** 2.4
    m = np.array([[.4124564, .3575761, .1804375], [.2126729, .7151522, .0721750], [.0193339, .1191920, .9503041]], np.float32)
    xyz = lin @ m.T / np.array([.95047, 1., 1.08883], np.float32)
    f = np.where(xyz > .008856, np.cbrt(np.maximum(xyz, 1e-9)), 7.787 * xyz + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


def delta_e2000(a, b):
    l1, a1, b1, l2, a2, b2 = a[..., 0], a[..., 1], a[..., 2], b[..., 0], b[..., 1], b[..., 2]
    c7 = ((np.hypot(a1, b1) + np.hypot(a2, b2)) / 2) ** 7
    g = .5 * (1 - np.sqrt(c7 / (c7 + 25. ** 7)))
    a1, a2 = a1 * (1 + g), a2 * (1 + g)
    c1, c2 = np.hypot(a1, b1), np.hypot(a2, b2)
    h1, h2 = np.degrees(np.arctan2(b1, a1)) % 360, np.degrees(np.arctan2(b2, a2)) % 360
    none = c1 * c2 == 0
    dh = np.where(none, 0, (h2 - h1 + 180) % 360 - 180)
    dl, dc, dh2 = l2 - l1, c2 - c1, 2 * np.sqrt(c1 * c2) * np.sin(np.radians(dh / 2))
    l, c = (l1 + l2) / 2, (c1 + c2) / 2
    h = np.where(none, h1 + h2, (h1 + dh / 2) % 360)
    t = 1 - .17 * np.cos(np.radians(h - 30)) + .24 * np.cos(np.radians(2 * h)) + .32 * np.cos(np.radians(3 * h + 6)) - .20 * np.cos(np.radians(4 * h - 63))
    sl, sc, sh = 1 + .015 * (l - 50) ** 2 / np.sqrt(20 + (l - 50) ** 2), 1 + .045 * c, 1 + .015 * c * t
    rc = 2 * np.sqrt(c ** 7 / (c ** 7 + 25. ** 7))
    rt = -np.sin(np.radians(60 * np.exp(-((h - 275) / 25) ** 2))) * rc
    return np.sqrt(np.maximum(0, (dl / sl) ** 2 + (dc / sc) ** 2 + (dh2 / sh) ** 2 + rt * (dc / sc) * (dh2 / sh)))


def _psnr(mse):
    return 99. if mse < 1.3e-10 else min(99., float(-10 * np.log10(mse)))


def _steps(got, ref):
    """False jumps between neighbours, in 10-bit steps: 99.9th percentile.

    Places near a real edge in the master are left out, since a codec's
    handling of edges is a different fault and is measured elsewhere.
    """
    worst = 0.
    for turn in (False, True):
        g, r = (got[:, ::4].swapaxes(0, 1), ref[:, ::4].swapaxes(0, 1)) if turn else (got[::4], ref[::4])
        dr = np.abs(np.diff(r, axis=1)).max(2)
        count = np.cumsum(np.pad(dr > 6 / 1023, ((0, 0), (25, 24))), axis=1, dtype=np.int32)
        smooth = count[:, 48:] == count[:, :-48]
        if smooth.mean() < .05:
            continue
        extra = np.abs(np.abs(np.diff(g, axis=1)).max(2) - dr)
        worst = max(worst, float(np.percentile(extra[smooth[:, :extra.shape[1]]], 99.9)))
    return worst * 1023


def measure(got, master, key):
    """got: float RGBA, top row first. master: uint16 RGB or RGBA."""
    ref = np.asarray(master, dtype=np.float32) / 65535
    got = np.asarray(got, dtype=np.float32)
    out = {}
    alpha = ref.shape[2] == 4
    if alpha:
        ga, ra = got[..., 3:4], ref[..., 3:4]
        d = np.abs(ga - ra)
        out['alpha_max'] = float(d.max() * 1023)
        out['alpha_mean'] = float(d.mean() * 1023)
        out['alpha_steps'] = _steps(ga, ra)
        got_c, ref_c = np.clip(got[..., :3], 0, 1) * ga, ref[..., :3] * ra  # what a compositor adds
    else:
        got_c, ref_c = got[..., :3], ref
    diff = got_c - ref_c
    out['psnr'] = _psnr(float(np.mean(diff.astype(np.float64) ** 2)))
    bias = diff.reshape(-1, 3).mean(0)
    out['shift'] = float(np.abs(bias).max() * 1023)
    out['max'] = float(np.percentile(np.abs(diff[::2, ::2]), 99.99) * 1023)
    out['steps'] = _steps(got_c, ref_c)
    de = delta_e2000(_lab(got_c[1::3, 1::3]), _lab(ref_c[1::3, 1::3]))
    out['de_mean'], out['de_99'] = float(de.mean()), float(np.percentile(de, 99))
    if key in ('grey_ramp', 'alpha_ramp'):
        row = got_c[got.shape[0] // 4, :, 1] if key == 'grey_ramp' else got[got.shape[0] // 4, :, 3]
        out['levels'] = int(len(np.unique(np.round(row * 65535))))
    return out


def png(rgb8):
    """A small PNG, using nothing but the standard library."""
    h, w = rgb8.shape[:2]
    raw = np.concatenate([np.zeros((h, 1), np.uint8), rgb8.reshape(h, -1)], 1).tobytes()
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')


# Where each close-up looks: centre x, centre y, size in pixels, repeat.
CROPS = {'grey_ramp': (.35, .6875, 400, 1), 'dark_ramp': (.5, .5, 640, 1), 'grey_drift': (.5, .5, 640, 1), 'colour_ramps': (.3, .4167, 560, 1),
         'colour_blends': (.5, .375, 640, 1), 'dusk': (.35, .45, 640, 1), 'hue_field': (.62, .3, 640, 1), 'soft_glows': (.45, .5, 640, 1),
         'dusk_grain': (.35, .45, 160, 4), 'colour_text': (.05, .10, 160, 4), 'luma_zone': (.80, .5, 160, 4), 'chroma_zone': (.72, .5, 160, 4),
         'confetti': (.5, .5, 160, 4), 'heavy_grain': (.5, .5, 160, 4), 'hard_edges': (.5, .30, 160, 4), 'alpha_ramp': (.35, .6875, 400, 1),
         'alpha_smoke': (.5, .5, 640, 1), 'alpha_glow': (.40, .5, 640, 1), 'alpha_title': (.2, .36, 320, 2)}


def crops(got, master, key):
    """The same close-up as it looks, and with contrast raised around the master."""
    ref = np.asarray(master, dtype=np.float32) / 65535
    cx, cy, size, repeat = CROPS.get(key, (.5, .5, 320, 2))
    H, W = ref.shape[:2]
    if repeat == 1:  # the same part of the scene at any resolution
        size = max(96, size * W // 3840)
    w, h = min(size, W), min(size * 9 // 16, H)
    x, y = int(np.clip(cx * W - w / 2, 0, W - w)), int(np.clip(cy * H - h / 2, 0, H - h))
    cut = np.s_[y:y + h, x:x + w]
    r, g = ref[cut], np.asarray(got[cut], dtype=np.float32)
    if ref.shape[2] == 4:  # show alpha itself, the part this set is about
        r, g = np.repeat(r[..., 3:4], 3, 2), np.repeat(g[..., 3:4], 3, 2)
    r, g = r[..., :3], np.clip(g[..., :3], 0, 1)
    low, high = r.reshape(-1, 3).min(0), r.reshape(-1, 3).max(0)
    gain = float(np.clip(.8 / max(float((high - low).max()), 1e-4), 1, 40))
    mid = (low + high) / 2
    def make(a):
        a = np.repeat(np.repeat((np.clip(a, 0, 1) * 255 + .5).astype(np.uint8), repeat, 0), repeat, 1)
        return png(a)
    return make(g), make((g - mid) * gain + .5), gain
