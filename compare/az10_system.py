# SPDX-License-Identifier: MIT
"""What Windows says about this computer: display rates and processor use.

displays() gives the exact refresh rate of every display, and which one
TouchDesigner is on.

TouchDesigner's 60 fps clock and a display that runs at 59.98 Hz slide past
each other once every 47 seconds. TouchDesigner then skips frames for a second
or two, whatever is playing. Windows settings can round such a rate to 60.
"""
import ctypes
import os
import struct


def processor_seconds():
    """Busy processor time of the whole computer since it started, in core seconds, or None."""
    try:
        idle, kernel, user = ctypes.c_uint64(), ctypes.c_uint64(), ctypes.c_uint64()
        if not ctypes.WinDLL('kernel32').GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user)):
            return None
        return (kernel.value + user.value - idle.value) / 1e7  # kernel time includes idle time
    except Exception:
        return None


def displays():
    """[{name, hz, here}], or [] where Windows does not say."""
    try:
        user = ctypes.WinDLL('user32')
        paths, modes = ctypes.c_uint32(), ctypes.c_uint32()
        if user.GetDisplayConfigBufferSizes(2, ctypes.byref(paths), ctypes.byref(modes)):  # 2: active displays only
            return []
        p, m = ctypes.create_string_buffer(72 * max(1, paths.value)), ctypes.create_string_buffer(64 * max(1, modes.value))
        if user.QueryDisplayConfig(2, ctypes.byref(paths), p, ctypes.byref(modes), m, None):
            return []
        here = window_display(user)
        out = []
        for i in range(paths.value):
            path = p.raw[72 * i:72 * i + 72]
            top, bottom = struct.unpack_from('<II', path, 48)
            device = info(user, 1, 84, path[0:12])[20:84].decode('utf-16-le').split('\0')[0]
            name = info(user, 2, 420, path[20:32])[36:164].decode('utf-16-le').split('\0')[0]
            if top and bottom:
                out.append({'name': name or 'Built-in display', 'hz': round(top / bottom, 4), 'here': bool(here) and device == here})
        return out
    except Exception:
        return []


def info(user, kind, size, which):
    b = ctypes.create_string_buffer(struct.pack('<II', kind, size) + which, size)
    return b.raw if user.DisplayConfigGetDeviceInfo(b) == 0 else bytes(size)


def window_display(user):
    """Windows' name for the display with this program's largest window on it."""
    best = [0, None]
    kind = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)

    def look(window, _):
        owner, box = ctypes.c_uint32(), (ctypes.c_int32 * 4)()
        user.GetWindowThreadProcessId(ctypes.c_void_p(window), ctypes.byref(owner))
        if owner.value == os.getpid() and user.IsWindowVisible(ctypes.c_void_p(window)) and user.GetWindowRect(ctypes.c_void_p(window), box):
            area = (box[2] - box[0]) * (box[3] - box[1])
            if area > best[0]:
                best[:] = area, window
        return 1
    user.EnumWindows(kind(look), None)
    if not best[1]:
        return None
    user.MonitorFromWindow.restype = ctypes.c_void_p
    b = ctypes.create_string_buffer(struct.pack('<I', 104), 104)
    if not user.GetMonitorInfoW(ctypes.c_void_p(user.MonitorFromWindow(ctypes.c_void_p(best[1]), 2)), b):
        return None
    return b.raw[40:104].decode('utf-16-le').split('\0')[0]


def problem(hz, rate=60.):
    """What a display's rate does to a project that runs at `rate`, or ''."""
    times = max(1, round(hz / rate))
    off = abs(hz / times - rate)
    if off <= .01:  # at most one short burst in 100 seconds, and common on laptops: 60.004 Hz
        return ''
    if off < 1:
        return 'It runs at %.3f Hz, so TouchDesigner can skip frames about every %.0f seconds, whatever is playing.' % (hz, 1 / off)
    return 'It runs at %.3f Hz, which is not a multiple of %g, so motion cannot be even.' % (hz, rate)


if __name__ == '__main__':
    print(displays(), processor_seconds())
