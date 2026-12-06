"""Puts clang and lld for Android (Termux's builds, Apache 2.0 with LLVM exception) in the app's
library folder, for "Compile to Native".

They run from the app's library folder, the one place Android lets an app run its own programs
from, so every file must be named lib*.so: the programs become libppclang.so and libpplld.so, the
libraries libtx_<name>.so, and their references to each other are renamed to match (patchelf).
Package versions come from Termux's index, so the newest are used.
Usage: termux_toolchain.py <work dir> <jniLibs/arm64-v8a dir>
"""
import glob
import os
import shutil
import subprocess
import sys
import urllib.request

REPO = 'https://packages.termux.dev/apt/termux-main'
PACKAGES = ['clang', 'lld', 'libllvm', 'libc++', 'zlib', 'zstd', 'libxml2', 'libffi', 'liblzma',
            'libiconv', 'libandroid-glob']
ANDROID_LIBS = {'libc.so', 'libm.so', 'libdl.so', 'liblog.so'}


def index():
    text = urllib.request.urlopen(f'{REPO}/dists/stable/main/binary-aarch64/Packages').read().decode()
    out = {}
    for block in text.split('\n\n'):
        fields = dict(line.split(': ', 1) for line in block.splitlines() if ': ' in line and not line.startswith(' '))
        if 'Package' in fields:
            out[fields['Package']] = fields['Filename']
    return out


def run(*a):
    return subprocess.run(a, check=True, capture_output=True, text=True).stdout


def main():
    work, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    root = os.path.join(work, 'root')
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(os.path.join(work, 'debs'), exist_ok=True)
    files = index()
    for p in PACKAGES:
        deb = os.path.join(work, 'debs', os.path.basename(files[p]))
        if not os.path.exists(deb):
            urllib.request.urlretrieve(f'{REPO}/{files[p]}', deb)
        run('dpkg-deb', '-x', deb, root)
    usr = os.path.join(root, 'data/data/com.termux/files/usr')
    clang = sorted(glob.glob(f'{usr}/bin/clang-[0-9]*'))[-1]
    programs = {clang: 'libppclang.so', f'{usr}/bin/lld': 'libpplld.so'}
    # the libraries the programs need, found by following their references
    names = {}          # soname wanted -> file
    for f in glob.glob(f'{usr}/lib/*.so*'):
        if os.path.isfile(f):
            names.setdefault(os.path.basename(f), f)
    renamed = {}        # soname -> new name
    todo = list(programs)
    seen = set()
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        for n in run('patchelf', '--print-needed', f).split():
            if n in ANDROID_LIBS or n in renamed:
                continue
            if n not in names:
                sys.exit(f'error: {os.path.basename(f)} needs {n}, which none of the packages has')
            base = n.split('.so')[0].removeprefix('lib').replace('+', 'x').replace('-', '_')
            renamed[n] = f'libtx_{base}.so'
            todo.append(names[n])
    copies = dict(programs)
    for n, new in renamed.items():
        copies[os.path.realpath(names[n])] = new
    for src, new in copies.items():
        dst = os.path.join(out, new)
        shutil.copyfile(src, dst)
        os.chmod(dst, 0o755)
        run('patchelf', '--remove-rpath', dst)
        if new.startswith('libtx_'):
            run('patchelf', '--set-soname', new, dst)
        for old, n2 in renamed.items():
            run('patchelf', '--replace-needed', old, n2, dst)
    total = sum(os.path.getsize(os.path.join(out, n)) for n in copies.values())
    print(f'clang ({os.path.basename(clang)}) and lld ready: {len(copies)} files, {total >> 20} MB')


if __name__ == '__main__':
    main()
