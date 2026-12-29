# SPDX-License-Identifier: MIT
"""Makes the release downloads.

  package.py sources OUT                 the library sources that build-all.sh downloaded
  package.py downloads BINARIES VERSION OUT   the plugin and the test kit, from built files
  package.py checksums OUT               SHA256SUMS.txt for every ZIP in OUT
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUBMODULES = ('3rdparty/jinja', '3rdparty/markupsafe', '3rdparty/Vulkan-Headers', '3rdparty/fast_float', '3rdparty/glad')


def read(path):
    with open(os.path.join(REPO, path), 'rb') as f:
        return f.read()


def pack(path, root, items):
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, data in items:
            z.writestr(root + '/' + name, data)
    print(os.path.basename(path), os.path.getsize(path))


def downloads(binaries, version, out):
    built = {}
    for name in ('AZ10MovieInTOP.dll', 'AZ10AudioInCHOP.dll', 'make_clips.exe'):
        with open(os.path.join(binaries, name), 'rb') as f:
            built[name] = f.read()
    licences = [('licenses/' + n, read('plugin/licenses/' + n)) for n in sorted(os.listdir(os.path.join(REPO, 'plugin/licenses')))]
    licences.append(('LICENSE.txt', read('LICENSE')))
    pack(os.path.join(out, 'AZ10-TouchDesigner-Plugin-%s-Windows-x64.zip' % version), 'AZ10-TouchDesigner-Plugin',
         [('README.md', read('docs/Plugin.md')), ('Plugins/AZ10MovieInTOP.dll', built['AZ10MovieInTOP.dll']),
          ('Plugins/AZ10AudioInCHOP.dll', built['AZ10AudioInCHOP.dll'])] + licences)
    pack(os.path.join(out, 'AZ10-TouchDesigner-Test-Kit-%s-Windows-x64.zip' % version), 'AZ10-TouchDesigner-Test-Kit',
         [('README.md', read('docs/Testing.md')), ('Plugins/AZ10MovieInTOP.dll', built['AZ10MovieInTOP.dll']),
          ('tools/make_clips.exe', built['make_clips.exe']), ('tools/make_clips.cpp', read('compare/tools/make_clips.cpp'))]
         + [(n, read('compare/' + n)) for n in sorted(os.listdir(os.path.join(REPO, 'compare'))) if n.endswith('.py')] + licences)


def sources(out):
    """The libraries as they were downloaded, before our patches, in the folders build-all.sh looks for."""
    work = os.path.join(REPO, 'plugin', 'work', 'src')
    tmp = tempfile.mkdtemp()
    try:
        for name in ('ffmpeg', 'libplacebo', 'zstd', 'glslang', 'vulkan-headers', 'nv-codec-headers', 'az10'):
            for part in ('',) + (SUBMODULES if name == 'libplacebo' else ()):
                to = os.path.join(tmp, name, part)
                os.makedirs(to, exist_ok=True)
                tar = subprocess.run(['git', '-C', os.path.join(work, name, part), 'archive', 'HEAD'], stdout=subprocess.PIPE, check=True).stdout
                subprocess.run(['tar', 'x', '-C', to], input=tar, check=True)
        path = os.path.join(os.path.abspath(out), 'AZ10-TouchDesigner-Third-Party-Sources.zip')
        subprocess.run(['zip', '-qr9X', path, '.'], cwd=tmp, check=True)
        print(os.path.basename(path), os.path.getsize(path))
    finally:
        shutil.rmtree(tmp)


def checksums(out):
    with open(os.path.join(out, 'SHA256SUMS.txt'), 'w', newline='\n') as f:
        for name in sorted(os.listdir(out)):
            if name.endswith('.zip'):
                with open(os.path.join(out, name), 'rb') as z:
                    f.write('%s  %s\n' % (hashlib.sha256(z.read()).hexdigest(), name))


if __name__ == '__main__':
    {'sources': sources, 'downloads': downloads, 'checksums': checksums}[sys.argv[1]](*sys.argv[2:])
