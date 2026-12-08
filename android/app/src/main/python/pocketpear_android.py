"""The Android app's side of the emulator: imports, the game list, and running a game.

Kotlin calls these through Chaquopy. The emulator itself is the prototype (emu.py and friends),
unchanged except that frames go to a callback instead of PNG files and touches come from the
screen instead of a script.
"""
import json
import os
import plistlib
import shutil
import stat
import sys
import threading
import struct
import zipfile

CACHE_IN_ROOT = 'System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7s'
_emu = None
_log = None


def setup(files_dir, native_dir, cache_dir, data_dir=None):
    """data_dir is where games keep their Documents, Library and tmp: a folder the player
    can see (Internal storage/PocketPear/data) when the app has all-files access, else the
    app's private storage."""
    os.environ['HOME'] = files_dir
    os.environ['TMPDIR'] = cache_dir
    private = os.path.join(files_dir, 'data')
    data_dir = data_dir or private
    os.environ['PP_DATA'] = data_dir
    if os.path.realpath(data_dir) != os.path.realpath(private):
        _move_data(private, data_dir)
    os.environ['PP_FRAMES'] = ''
    os.environ['LIBUNICORN_PATH'] = native_dir
    os.environ['LIBPPCPU_PATH'] = os.path.join(native_dir, 'libppcpu.so')
    os.environ.setdefault('PP_CPU', 'dynarmic')   # the JIT; Unicorn if it cannot load
    os.environ.setdefault('PP_TOUCH_SPACE', 'frame')
    # never let a light game run faster than real time (slow ones are left as they are)
    os.environ.setdefault('PP_CLOCK', 'paced')
    import sched
    sched.CLOCK.__init__()
    for d in ('firmware', 'apps', 'data'):
        os.makedirs(os.path.join(files_dir, d), exist_ok=True)


# ---------------------------------------------------------------------------- imports
def _extract(zf, members, prefix, dest, progress, label):
    """Extract zip members under prefix into dest, keeping symlinks (zipfile does not)."""
    total = sum(m.file_size for m in members) or 1
    done = 0
    last = -1
    for m in members:
        rel = m.filename[len(prefix):]
        if not rel or rel.startswith('/') or '..' in rel.split('/'):
            continue
        out = os.path.join(dest, rel)
        mode = (m.external_attr >> 16) & 0xffff
        if m.is_dir():
            os.makedirs(out, exist_ok=True)
        elif stat.S_ISLNK(mode):
            os.makedirs(os.path.dirname(out), exist_ok=True)
            target = zf.read(m).decode('utf-8')
            if os.path.lexists(out):
                os.remove(out)
            os.symlink(target, out)
        else:
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with zf.open(m) as src, open(out, 'wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
        done += m.file_size
        pct = done * 100 // total
        if pct != last and progress is not None:
            last = pct
            progress.onProgress(label, pct)


def import_firmware(fds, names, files_dir, progress=None):
    """Firmware as the user has it: a .dmg, a .zip (of a .dmg or of the root folder), or the
    split parts (.001, .002, ...) of either, picked together. Returns a message for the user."""
    import fwimport
    parts = sorted(zip(list(names), list(fds)), key=lambda p: p[0])
    try:
        src = fwimport.Source([fd for _, fd in parts])
        dest = os.path.join(files_dir, 'firmware', 'root')
        tmp = dest + '.new'
        if os.path.exists(tmp):
            shutil.rmtree(tmp)
        head = src.pread(4, 0)
        if head == b'7z\xbc\xaf':
            return 'That is a 7z archive. Pick the .zip or .dmg inside it, or its split parts (.001, .002, ...).'
        if head[:2] == b'PK':
            msg = _firmware_from_zip(src, files_dir, tmp, progress)
            if msg:
                return msg
        else:
            try:
                vol = fwimport.open_volume(src)
            except ValueError as e:
                return f'Could not read that file as a disk image ({e}).'
            fwimport.extract_hfs(vol, tmp, progress)
        if not os.path.exists(os.path.join(tmp, CACHE_IN_ROOT)):
            shutil.rmtree(tmp, ignore_errors=True)
            return 'That image has no ' + CACHE_IN_ROOT + ' - it needs the root filesystem of an iPhone 5 firmware (iOS 6 or iOS 10.3.4).'
        if os.path.exists(dest):
            shutil.rmtree(dest)
        os.rename(tmp, dest)
        return 'Firmware imported.'
    finally:
        for _, fd in parts:
            os.close(fd)


# Firmware given as a .zip: either the root folder zipped up (its files are extracted as they are)
# or a zip holding the .dmg (read in place when stored uncompressed, otherwise unzipped to the
# cache first).
def _firmware_from_zip(src, files_dir, tmp, progress):
    import fwimport
    zf = zipfile.ZipFile(fwimport.SourceFile(src))
    names = zf.namelist()
    hit = next((n for n in names if n.endswith(CACHE_IN_ROOT)), None)
    if hit is not None:                                  # the root folder itself, zipped
        prefix = hit[:-len(CACHE_IN_ROOT)]
        members = [m for m in zf.infolist() if m.filename.startswith(prefix)]
        _extract(zf, members, prefix, tmp, progress, 'Firmware')
        return None
    dmgs = sorted((m for m in zf.infolist() if m.filename.lower().endswith('.dmg')),
                  key=lambda m: -m.file_size)
    if not dmgs:
        return 'That zip has no .dmg and no root filesystem in it.'
    m = dmgs[0]
    if m.compress_type == zipfile.ZIP_STORED:            # read it where it is
        local = src.pread(30, m.header_offset)
        n, x = struct.unpack_from('<HH', local, 26)
        vol_src = _Slice(src, m.header_offset + 30 + n + x, m.file_size)
        fwimport.extract_hfs(fwimport.open_volume(vol_src), tmp, progress)
        return None
    cache = os.path.join(os.path.dirname(files_dir.rstrip('/')), 'cache', 'firmware.dmg')
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    try:
        with zf.open(m) as a, open(cache, 'wb') as b:
            done, last = 0, -1
            while True:
                buf = a.read(8 << 20)
                if not buf:
                    break
                b.write(buf)
                done += len(buf)
                pct = done * 100 // max(1, m.file_size)
                if progress is not None and pct != last:
                    last = pct
                    progress.onProgress('Unzipping the disk image', pct)
        fd = os.open(cache, os.O_RDONLY)
        try:
            fwimport.extract_hfs(fwimport.open_volume(fwimport.Source([fd])), tmp, progress)
        finally:
            os.close(fd)
    finally:
        if os.path.exists(cache):
            os.remove(cache)
    return None


class _Slice:
    def __init__(self, src, off, size):
        self.src, self.off, self.size = src, off, size

    def pread(self, n, off):
        n = max(0, min(n, self.size - off))
        return self.src.pread(n, self.off + off)


def import_ipa(fd, files_dir, progress=None):
    """A decrypted .ipa (zip with Payload/<name>.app). Returns a message for the user."""
    with os.fdopen(fd, 'rb') as f, zipfile.ZipFile(f) as zf:
        apps = sorted({n.split('/')[1] for n in zf.namelist()
                       if n.startswith('Payload/') and n.count('/') >= 2 and n.split('/')[1].endswith('.app')})
        if not apps:
            return 'That file has no Payload/*.app - is it an .ipa?'
        app = apps[0]
        prefix = 'Payload/' + app + '/'
        exe = _executable_name(zf, prefix)
        if exe is not None:
            import emu as emu_mod
            try:
                with zf.open(prefix + exe) as fh:
                    emu_mod.check_runnable(fh.read(4096))
            except emu_mod.UnsupportedGame as ex:
                return str(ex)
        dest = os.path.join(files_dir, 'apps', app)
        if os.path.exists(dest):
            shutil.rmtree(dest)
        members = [m for m in zf.infolist() if m.filename.startswith(prefix)]
        _extract(zf, members, prefix, dest, progress, app)
    return f'{_display_name(dest)} imported.'


def _executable_name(zf, prefix):
    """The app's executable (CFBundleExecutable in its Info.plist), or None."""
    try:
        import plistlib
        return plistlib.loads(zf.read(prefix + 'Info.plist'))['CFBundleExecutable']
    except Exception:
        return None


def _display_name(app_dir):
    try:
        info = plistlib.load(open(os.path.join(app_dir, 'Info.plist'), 'rb'))
        return info.get('CFBundleDisplayName') or info.get('CFBundleName') or os.path.basename(app_dir)
    except Exception:
        return os.path.basename(app_dir)


def firmware_ready(files_dir):
    return os.path.exists(os.path.join(files_dir, 'firmware', 'root', CACHE_IN_ROOT))


# The installed games, as JSON for the app's home screen: each .app folder with its display name.
def list_apps(files_dir):
    d = os.path.join(files_dir, 'apps')
    out = []
    for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        if name.endswith('.app'):
            out.append({'name': _display_name(os.path.join(d, name)), 'path': os.path.join(d, name)})
    return json.dumps(out)


def _norm(t):
    return ''.join(c for c in str(t).lower() if c.isalnum())


def find_app(files_dir, query):
    """The installed game a name or bundle ID means, as JSON {name, path}; '' if none.
    An exact match (ignoring case, spaces and punctuation) on the shown name, the bundle's
    name, its ID or its folder wins; then a name that contains the other."""
    q = _norm(query)
    if not q:
        return ''
    d = os.path.join(files_dir, 'apps')
    games = []
    for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        if not name.endswith('.app'):
            continue
        path = os.path.join(d, name)
        try:
            info = plistlib.load(open(os.path.join(path, 'Info.plist'), 'rb'))
        except Exception:
            info = {}
        keys = [_display_name(path), info.get('CFBundleName'), info.get('CFBundleDisplayName'),
                info.get('CFBundleIdentifier'), name[:-4]]
        games.append((_display_name(path), path, [_norm(k) for k in keys if k]))
    for shown, path, keys in games:
        if q in keys:
            return json.dumps({'name': shown, 'path': path})
    near = [(min(abs(len(k) - len(q)) for k in keys if k and (q in k or k in q)), shown, path)
            for shown, path, keys in games if any(k and len(k) >= 3 and (q in k or k in q) for k in keys)]
    if near:
        _, shown, path = min(near)
        return json.dumps({'name': shown, 'path': path})
    return ''


def app_icon(files_dir, app_path):
    """Path of a PNG of the game's home screen icon, read from its own bundle; '' if none."""
    try:
        import appicon
        return appicon.icon_png(app_path, os.path.join(files_dir, 'cache', 'icons')) or ''
    except Exception as e:
        print(f'[icon] {os.path.basename(app_path)}: {e}')
        return ''


def remove_app(path):
    shutil.rmtree(path, ignore_errors=True)


def _move_data(src, dest):
    """Move game data kept in private storage before the visible folder existed. A game that
    already has a folder at dest keeps it; its private copy is left where it was."""
    try:
        os.makedirs(dest, exist_ok=True)
        top = os.path.dirname(dest.rstrip('/'))
        if not os.path.exists(os.path.join(top, '.nomedia')):
            open(os.path.join(top, '.nomedia'), 'w').close()   # keep game images out of the gallery
        if not os.path.isdir(src):
            return
        for name in os.listdir(src):
            if not os.path.exists(os.path.join(dest, name)):
                shutil.move(os.path.join(src, name), os.path.join(dest, name))
    except OSError:
        pass                                        # a game then just starts with fresh data


def data_path(path):
    """The folder holding a game's saves and settings (as emu.py names it)."""
    name = os.path.basename(path.rstrip('/')).rsplit('.', 1)[0]
    return os.path.join(os.environ['PP_DATA'], name)


def clear_data(path):
    """Delete a game's saves and settings, as deleting and reinstalling the app did on iOS."""
    shutil.rmtree(data_path(path), ignore_errors=True)


# ---------------------------------------------------------------------------- running
class _Log:
    """stdout during a run. Important lines (and whole tracebacks) go to run.log and to the app,
    which keeps them for a stop message; with a detailed log, every line goes to run.log too."""
    SHOW = ('[log]', '[emu]', '[gles] host', '[gles] renderbuffer', '[displaylink] tick 1 ', 'Traceback',
            'Error', 'error', '[backboard] touch', 'exited', 'blocked for ever')

    def __init__(self, path, listener, detailed=False):
        self.f = open(path, 'w', buffering=1 << 16)
        self.detailed = detailed
        self.listener = listener
        self.part = ''
        self.in_traceback = False

    # Splits the output into lines: with Detailed log on everything goes to run.log; otherwise only
    # the lines in SHOW (and whole tracebacks) do. Those lines also go to the app (onLog).
    def write(self, s):
        if self.detailed:
            self.f.write(s)
        self.part += s
        while '\n' in self.part:
            line, self.part = self.part.split('\n', 1)
            # a traceback is shown whole: the line that raised is what matters
            show = self.in_traceback or any(k in line for k in self.SHOW)
            if line.startswith('Traceback'):
                self.in_traceback = True
            elif self.in_traceback and not line.startswith(' '):
                self.in_traceback = False       # the exception line ends it, and is shown
            if show:
                if not self.detailed:
                    self.f.write(line + '\n')
                try:
                    self.listener.onLog(line[:300])
                except Exception:
                    pass
        return len(s)

    def flush(self):
        self.f.flush()


def run(files_dir, app_path, listener, realtime=False, turn='auto', detailed_log=False):
    """Run a game until it exits or stop() is called. Blocks; call it on its own thread.
    realtime: the game's clock follows the real one, so a game too heavy for the phone plays
    at its proper speed with fewer frames, rather than in slow motion (the paced default)."""
    global _emu, _log
    import sched
    os.environ['PP_CLOCK'] = 'real' if realtime else 'paced'
    # turn: how to turn a landscape game drawn into a portrait picture (cw, ccw, none), or auto
    os.environ['PP_TURN'] = '' if turn in (None, 'auto') else str(turn)
    sched.CLOCK.__init__()
    log = _Log(os.path.join(files_dir, 'run.log'), listener, bool(detailed_log))
    log.f.write(f'[pocketpear] log: {"detailed" if detailed_log else "important lines only"}\n')
    _log = log
    old = sys.stdout, sys.stderr
    sys.stdout = sys.stderr = log
    try:
        import numpy as np
        import emu as emu_mod
        rootfs = os.path.join(files_dir, 'firmware', 'root')
        e = emu_mod.start(rootfs, app_path)
        _emu = e
        frames = [0]
        movie_rect = [None]
        last_shape = [None]

        def sink(rgba, w, h):
            frames[0] += 1
            img = np.frombuffer(rgba, np.uint8).reshape(h, w, 4)[::-1]   # GL rows are bottom-up
            turn = e.gles.display_turn()
            if (w, h, turn) != last_shape[0]:
                last_shape[0] = (w, h, turn)
                print(f'[screen] the game draws {w}x{h}' + (f', shown turned {turn}' if turn else ', shown as it is'))
            if turn:                       # a landscape game drawn into a portrait renderbuffer
                img = np.rot90(img, -1 if turn == 'cw' else 1)
                w, h = h, w
            if e.movies.playing():
                # the movie view is left transparent in the frame; the video goes under it there,
                # or over everything when its view is not on screen (a fullscreen player)
                hole = img[:, :, 3] == 0
                if hole.any():
                    ys, xs = np.nonzero(hole)
                    rect = (int(xs.min()), int(ys.min()), int(xs.max() - xs.min() + 1), int(ys.max() - ys.min() + 1), w, h)
                else:
                    rect = (0, 0, 0, 0, w, h)
                if rect != movie_rect[0]:
                    print(f'[movie] the frame leaves {"a hole at " + str(rect[:4]) if rect[2] else "no hole (the movie goes on top)"}')
                    movie_rect[0] = rect
                    listener.onMovieRect(*rect)
            listener.onFrame(np.ascontiguousarray(img).tobytes(), w, h)

        import mp4fix
        movie_cache = os.path.join(files_dir, 'cache', 'movies')

        def movie_event(event, pid, path, repeat):
            if path and event in ('play', 'resume'):
                path = mp4fix.even_sized(path, movie_cache)   # odd sizes: no Android decoder takes them
            listener.onMovie(event, pid, path or '', bool(repeat))
            if event in ('play', 'restart'):
                movie_rect[0] = None
        e.movies.sink = movie_event

        e.gles.frame_sink = sink

        def keyboard(show):
            listener.onKeyboard(bool(show))
        e.textinput.sink = keyboard
        e.run(0)
        listener.onLog(f'[pocketpear] stopped after {frames[0]} frames')
    except BaseException as ex:
        import emu as emu_mod
        if isinstance(ex, emu_mod.UnsupportedGame):
            listener.onLog(f'[pocketpear] {ex}')
        else:
            import traceback
            traceback.print_exc()
            listener.onLog(f'[pocketpear] {type(ex).__name__}: {ex}')
    finally:
        sys.stdout, sys.stderr = old
        log.flush()
        listener.onExit()


def touch(kind, x, y):
    """kind: 'down', 'move' or 'up'; x, y in the game's frame pixels."""
    e = _emu
    if e is not None:
        e.kernel.touches.inject(kind, float(x), float(y))


def touches(ids, xs, ys, lifted):
    """Every finger on the screen, in the game's frame pixels; lifted is the pointer id that has
    just gone up (it is still in the lists), or -1."""
    e = _emu
    if e is not None:
        e.kernel.touches.inject_all(list(ids), list(xs), list(ys), int(lifted))


def type_text(text):
    """Text typed on the phone's keyboard, for the field the game is editing."""
    e = _emu
    if e is not None:
        e.textinput.type_text(str(text))


def backspace(count=1):
    e = _emu
    if e is not None:
        e.textinput.backspace(int(count))


def enter():
    e = _emu
    if e is not None:
        e.textinput.enter()


def tilt(ax, ay, az, rotation):
    """The phone's accelerometer (m/s^2, its own axes) and its screen rotation (0-3, Surface.ROTATION_*),
    as the iPhone's accelerometer would read it held the way the game's picture is shown."""
    e = _emu
    if e is None or getattr(e, 'accel', None) is None:
        return
    g = 9.80665
    # to the axes of the screen as the player sees it (x right, y up)
    rotation = int(rotation) & 3
    sx, sy = [(ax, ay), (-ay, ax), (-ax, -ay), (ay, -ax)][rotation]
    # to the iPhone's axes, for the game's interface orientation (the picture is shown upright)
    o = getattr(getattr(e, 'ui', None), 'orientation', 1)
    x, y = {1: (sx, sy), 2: (-sx, -sy), 3: (sy, -sx), 4: (-sy, sx)}.get(o, (sx, sy))
    # Android reads +g out of the screen lying face up; iOS reads -1 there
    e.accel.set(-x / g, -y / g, -az / g)


def note(line):
    """A line from the app's side (the movie player) for the run log."""
    print(line)


def movie_done(pid, error):
    """The host player reached the end of a movie (or could not play it)."""
    e = _emu
    if e is not None:
        e.movies.inbox.append(('done', int(pid), 1 if error else 0))


def movie_info(pid, seconds, width, height):
    e = _emu
    if e is not None:
        e.movies.inbox.append(('info', int(pid), float(seconds), (float(width), float(height))))


# Asks a running game to stop (the Back button): the emulator stops at the next instruction it can.
def stop():
    e = _emu
    if e is not None:
        e.quit = True
        try:
            e.uc.emu_stop()
        except Exception:
            pass


def log_text(files_dir, head_lines=150, tail_chars=150_000):
    """The run log for the clipboard: all of it if it is short, else its start and its end
    (the start says what was run, the end says how it stopped). The clipboard holds about
    1 MB, so a long log cannot go whole."""
    if _log is not None:
        try:
            _log.flush()
        except Exception:
            pass
    path = os.path.join(files_dir, 'run.log')
    try:
        with open(path, 'r', errors='replace') as f:
            text = f.read()
    except OSError:
        return ''
    if len(text) <= tail_chars + 20_000:
        return text
    head = ''.join(text.splitlines(True)[:head_lines])
    tail = text[-tail_chars:]
    tail = tail[tail.find('\n') + 1:]
    skipped = len(text) - len(head) - len(tail)
    return f'{head}\n... ({skipped:,} characters left out) ...\n\n{tail}'
