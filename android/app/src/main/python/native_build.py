"""Compile to Native: turns an imported game's ARM code into a native library on the phone.

The recompiler (native/recomp) writes the game's code as C; the bundled clang compiles it and lld
links it against the native player (libppnative.so). Everything stays in the app's private storage:
nothing of the game leaves the phone. The result runs in NativeGameActivity.
"""
import hashlib
import json
import os
import plistlib
import shutil
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor

import recomp

# what the compiled code expects of the runtime; bumping it asks for a recompile
BUILD_VERSION = 1


def _native_dir():
    return os.environ['LIBUNICORN_PATH']        # the app's library folder (set by setup)


def _executable(app_path):
    info = plistlib.load(open(os.path.join(app_path, 'Info.plist'), 'rb'))
    return os.path.join(app_path, info['CFBundleExecutable'])


def _out_dir(files_dir, app_path):
    return os.path.join(files_dir, 'native', os.path.basename(app_path.rstrip('/')))


def _sha1(path):
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def status(files_dir, app_path):
    """JSON: {"ready": bool, "library": path, "exe": path} for a game compiled for this build."""
    out = _out_dir(files_dir, app_path)
    lib = os.path.join(out, 'game.so')
    try:
        meta = json.load(open(os.path.join(out, 'build.json')))
        exe = _executable(app_path)
        ready = (os.path.exists(lib) and meta.get('version') == BUILD_VERSION
                 and meta.get('exe_size') == os.path.getsize(exe) and meta.get('exe_mtime') == os.path.getmtime(exe))
    except Exception:
        ready = False
    return json.dumps({'ready': ready, 'library': lib, 'exe': _executable(app_path) if ready else ''})


def remove(files_dir, app_path):
    shutil.rmtree(_out_dir(files_dir, app_path), ignore_errors=True)


def compile_game(files_dir, cache_dir, app_path, header, progress=None):
    """Recompiles, compiles and links the game (header: the path of cpu.h, the ABI between the game's code
    and the player). Returns a message for the player."""
    def say(text, pct):
        if progress is not None:
            progress.onProgress(text, pct)

    t0 = time.time()
    exe = _executable(app_path)
    out = _out_dir(files_dir, app_path)
    work = os.path.join(cache_dir, 'native-build', os.path.basename(app_path.rstrip('/')))
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    os.makedirs(out, exist_ok=True)

    say('Reading the game\'s code', 2)
    r = recomp.Recompiler(exe)
    r.discover()
    say('Writing it as C', 15)
    gen = os.path.join(work, 'gen')
    r.write(gen)
    shutil.copyfile(header, os.path.join(gen, 'cpu.h'))
    sources = sorted(f for f in os.listdir(gen) if f.endswith('.c'))

    native = _native_dir()
    env = dict(os.environ, LD_LIBRARY_PATH=native, TMPDIR=work)
    clang = os.path.join(native, 'libppclang.so')
    flags = ['--target=aarch64-linux-android26', '-O2', '-fPIC', '-ffreestanding', '-nostdinc',
             '-DPPN_FREESTANDING', '-w', '-I', gen, '-c']
    done = [0]

    def build(name):
        obj = os.path.join(work, name[:-2] + '.o')
        p = subprocess.run([clang, *flags, os.path.join(gen, name), '-o', obj], env=env, capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(f'{name}: {(p.stderr or p.stdout)[-2000:]}')
        done[0] += 1
        say(f'Compiling ({done[0]} of {len(sources)})', 20 + 70 * done[0] // len(sources))
        return obj

    with ThreadPoolExecutor(max(1, os.cpu_count() or 4)) as pool:
        objs = list(pool.map(build, sources))

    say('Linking', 92)
    lib_new = os.path.join(out, 'game.so.new')
    p = subprocess.run([os.path.join(native, 'libpplld.so'), '-flavor', 'gnu', '-shared', '-o', lib_new,
                        '-soname', 'ppgame.so', '-z', 'max-page-size=16384', '--hash-style=gnu',
                        *objs, os.path.join(native, 'libppnative.so')],
                       env=env, capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError('link: ' + (p.stderr or p.stdout)[-2000:])
    os.replace(lib_new, os.path.join(out, 'game.so'))
    json.dump({'version': BUILD_VERSION, 'exe_size': os.path.getsize(exe), 'exe_mtime': os.path.getmtime(exe),
               'exe_sha1': _sha1(exe), 'functions': len(r.functions)},
              open(os.path.join(out, 'build.json'), 'w'))
    shutil.rmtree(work, ignore_errors=True)
    say('Done', 100)
    return f'Compiled {len(r.functions)} functions in {time.time() - t0:.0f} seconds.'
