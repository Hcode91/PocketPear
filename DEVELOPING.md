# Working on PocketPear

A guide to the code for anyone who wants to fix a game, add a feature or just understand how it
works. The README covers using the app, building releases and the debugging switches; this file
explains how the pieces fit together and where to start reading.

## The idea in one paragraph

An iPhone game is ARM code that calls Apple's frameworks (UIKit, OpenGL ES, CoreFoundation...),
which in turn talk to the iOS kernel and to system daemons (SpringBoard, backboardd, the render
server, mediaserverd). PocketPear runs the game **and Apple's own frameworks**, taken from the
user's firmware, on an emulated ARM CPU. Only the layer underneath is imitated: the kernel's
system calls and Mach messages, and the few daemons a game talks to. Where a framework needs
hardware or a daemon that cannot exist here (the GPU driver, the audio server, the movie player,
the keychain), the framework's functions are replaced with Python versions that do the job on
Android instead.

## Where things are

| Folder | What it is |
| --- | --- |
| `prototype/` | The emulator, in Python. Runs on a computer too (see the README). |
| `prototype/services/` | Stand-ins for the iOS system daemons a game talks to. |
| `core/` | `libppcpu`, the fast CPU core: ARM on dynarmic's JIT, in C++. |
| `android/` | The Android app (Kotlin), which runs `prototype/` through Chaquopy (Python on Android). |
| `android/app/src/main/python/` | The glue between the app and the emulator, and the firmware importer. |
| `tools/` | Helpers for investigating a game: disassemblers and cross-reference finders over the user's shared cache. |

## How a game starts

1. **The app** (`MainActivity.kt`) lists the installed games. Tapping one starts
   `GameActivity.kt` in its own process, which calls `run()` in `pocketpear_android.py` on a
   background thread.
2. **`emu.py`** (`Emulator.setup`) loads the game the way the iOS kernel does: maps the game's
   executable, `dyld` (Apple's dynamic linker) and the dyld shared cache (every Apple framework
   in one file), then installs the replacements listed below over the frameworks.
3. **`dyld` runs**, as on a device: it binds the game to the frameworks and runs their
   initialisers. From here on everything is Apple's code or the game's, running on the emulated
   CPU, until it makes a system call.
4. **System calls** arrive in `kernel.py` (`Kernel.on_interrupt`). BSD calls are methods named
   `sys_<name>`, Mach traps `trap_<name>`, and Mach messages to kernel objects are answered in
   `mach.py`. Messages to system daemons go to `bootstrap.py` and the stand-ins in `services/`.
5. **UIApplication starts** when `services/backboard.py` sends the launch event, just as
   backboardd does. The game's delegate runs, it creates an OpenGL ES context, and from then on
   each presented frame goes to the phone screen.

## The main pieces

| File | Job |
| --- | --- |
| `emu.py` | Loads and runs the app; guest memory; guest-to-host paths; the screen size (iPhone 5, or iPad 2 for iPad-only games). |
| `cpu.py` | Chooses the CPU (dynarmic via `libppcpu`, or Unicorn) and gives both the same interface. |
| `sched.py` | Guest threads (a cooperative scheduler) and the guest clock. |
| `kernel.py`, `kqueue.py` | BSD system calls and Mach traps. |
| `mach.py`, `ports.py`, `migids.json` | Mach messages: kernel objects answered by MIG routine, and message queues between the game's own ports. |
| `bootstrap.py`, `services/` | launchd's service look-up, and the daemons: SpringBoard (`springboard.py`), backboardd with touches and the launch event (`backboard.py`), the Core Animation render server (`carender.py`), the system logger (`syslog.py`). |
| `hle.py` | Replacing a guest function with Python (`Stubs.replace`), and the pthread locks done that way. |
| `guestcall.py` | The reverse: Python calling guest functions (Objective-C messages, CoreFoundation...). |
| `gles.py`, `gles1.py` | OpenGL ES 2 and 1.1 on the phone's own GPU. ES 1's fixed-function pipeline is turned into generated shaders. |
| `uicompose.py` | Draws the game's UIKit views (menus made of views, not GL) over the GL frame. |
| `displaylink.py` | CADisplayLink, the 60 Hz tick many games draw from. |
| `movie.py`, `mp4fix.py` | MPMoviePlayerController: movies play on Android's own player under the game's frame. |
| `audio.py` | AudioQueue and system sounds: accepted, silent for now. |
| `keychain.py` | The keychain (`SecItem...`), kept per game in its save folder. |
| `fixedanswers.py`, `ios7.py`, `imports.py` | Smaller fixes: answers cached for speed, iOS 7 behaviour for apps built for it, symbols iOS 6 lacks. |
| `capabilities.py` | The device capability table (what MobileGestalt reports): iPhone 5 or iPad 2. |
| `pvrtc.py`, `appicon.py`, `sym.py` | PVRTC texture decoding, app icons, and symbol names for backtraces. |

## Two patterns you will see everywhere

**Replacing a guest function.** `hle.Stubs.replace(address, python_function, thumb)` overwrites
the start of a guest function with an `svc` and an index. When the game calls it, the kernel
runs the Python function instead. That function reads the guest's arguments from its registers
(`self.arg(n)`, or `self.args(n)`) and returns a value in r0. This is how GL, movies, audio and
the keychain are done. To find what to replace, look for the symbol name in `emu.syms` (for
example `'_SecItemAdd (Security)'` or `'-[UILabel initWithFrame:] (UIKit)'`).

**Calling guest code from Python.** Some replacements need the game's own frameworks (to make an
NSString, send an Objective-C message, post a notification). `guestcall.InlineCalls.run(gen)`
takes a generator that yields `(function address, [arguments])` and receives `(r0, r1)` back;
`keychain.py` is a short, readable example. `GuestCalls` does the same on the main thread while
its run loop is idle, for work that happens "between events".

## Fixing a game that doesn't work

1. Run it with **Detailed Log** on (or on a computer, which logs everything) and read the end of
   the log: a crash prints a backtrace with symbol names, and an exception prints Apple's own
   message.
2. Look for `unimplemented` lines (`[kernel] unimplemented bsd ...`, `[gles] ... not implemented`)
   and `look-up '...' -> unknown` lines (a daemon the game wanted).
3. Compare with what iOS does, then add the missing call or service in the matching file above.
4. Run a game that already works afterwards (Wipeout is the usual check) to make sure nothing
   else broke.

## Rules for contributions

- Push untested work to `dev`. Every push builds a test APK (download it from the run's page under
  *Actions*); releases are made only from `main`, so merge `dev` into `main` once a change has been
  tried on a phone.

- Never commit firmware, Apple code, games or anything taken from them. Everything Apple-made is
  read from the user's own firmware at run time.
- Keep the comments up to date: each file starts with what it does and why, and longer
  functions say what they are for.
