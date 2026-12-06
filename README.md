# PocketPear (alpha)

Play old iPhone and iPad games (iOS 6 to iOS 10 era) on an Android phone. PocketPear runs a game's own ARM code
together with Apple's own system frameworks, taken from a firmware image **you** supply. Only the
kernel is imitated (BSD system calls, Mach traps and messages), plus the system services an app
talks to, and OpenGL ES goes to the phone's own GPU.

**This is an alpha.** Few games work, most run slowly, and crashes are expected. It is a
research project, not a finished emulator.

PocketPear is an independent project. It is not affiliated with, endorsed by or connected to
Apple Inc. Apple, iPhone, iPad and iOS are trademarks of Apple Inc.

## What you need

- An Android phone with a 64-bit ARM processor (arm64), Android 8 or later. A recent, fast phone
  helps a lot.
- **Your own firmware:** the root file system of an iPhone 5 on iOS 6 (6.1.4) or iOS 10.3.4 (build
  14G61), as a decrypted `.dmg`, a `.zip` of it or of its folder, or split parts (`.001`,
  `.002`...). PocketPear does not include, download or decrypt any Apple software. iOS 10 runs
  games made for iOS 7 to 10 that need it; most older games run on either.
- **Your own games:** decrypted `.ipa` files of games you own.

## Getting started

PocketPear looks like a phone's home screen: your games as icons over a wallpaper, with
PocketPear's own tools in the dock at the bottom. It is all drawn by PocketPear itself, with no
images, icons or fonts from Apple.

1. Download `PocketPear-<version>.apk` from the [Releases](../../releases) page and install it.
2. Tap **Firmware** in the dock and pick your firmware file(s). This takes a while and needs
   about 1 GB free while it unpacks.
3. Tap **Add Game** in the dock and pick a game. Each game shows its own icon; swipe sideways if
   you have more games than fit on one page.
4. Tap the game to play. The first picture can take a few minutes to appear.

Long-press a game for more: its speed (real-time clock or smooth slow motion), turning its
picture, adding it to the home screen, clearing its saves, or removing it. Back ends a game.

**Saves** in the dock: saves go in `Internal storage/PocketPear` once you allow file access.
**Help** in the dock: copy the last game's log, the Detailed Log setting, reporting a problem,
and About.

Games made only for the iPad run as on an iPad 2 (a 1024x768 screen).

Games that steer by tilting read your phone's own tilt: hold the phone the way you want to play
when a level starts, as many games take that as level. When a game asks you to type (a name,
for example), your phone's keyboard comes up; tap the game if you put it away too early.

## Games

Known to reach play on a Galaxy S23: **Wipeout**, **BioShock**, **WWE SmackDown vs. Raw 2010**,
**Resident Evil: Degeneration**, **N.O.V.A.**, **Marble Blast Mobile** and **Putt-Putt Golf HD**
(an iPad-only game, run as on an iPad 2). Wipeout, Resident Evil, WWE, Putt-Putt and Marble Blast
also run on iOS 10.3.4. Others may start, stop on a missing feature, or not start at all. Sound
is partly missing.

## Reporting a problem

In **Help** in the dock, turn on **Detailed Log**, play until the problem happens, then tap **Copy
Last Game's Log**, tap **Report a Problem**, and paste the log into the form with the game's name
and your phone. Reports take logs and screenshots only: game, firmware and archive files are
removed from reports automatically, so never attach them.

## Licence

PocketPear is free software under the GNU General Public License, version 2 or (at your option)
any later version: see [LICENSE](LICENSE). It includes Unicorn (GPL-2.0), dynarmic (0BSD),
Chaquopy (MIT), Python (PSF licence), NumPy (BSD-3-Clause) and Pillow (HPND); see
[NOTICES.md](NOTICES.md).

No Apple code, firmware or apps belong in this repository (see `.gitignore`).

## Development

New to the code? [DEVELOPING.md](DEVELOPING.md) explains how the pieces fit together and where to
start reading.

- `prototype/` - the emulator itself (Python, with the CPU in `core/` on dynarmic's JIT, or
  Unicorn).
- `tools/` - helpers that read the user's shared cache: a disassembler by symbol name, and the
  generator for `prototype/bsdnums.json` (BSD system call numbers, taken from libsystem_kernel's
  own stubs).
- `android/` - the Android app.

### Releases

Add a `## <version>` section to [CHANGELOG.md](CHANGELOG.md), then open Actions → *Android APK* →
*Run workflow* and enter the version (for example `0.1.0-alpha`; a version with a hyphen is
published as a pre-release). CI builds the APK, signs it with the release key (the
`POCKETPEAR_KEYSTORE_B64` and `POCKETPEAR_KEYSTORE_PASSWORD` secrets; it refuses to publish
without them) and creates the release with that changelog section as its notes. Ordinary pushes
build a test APK signed with the test key in the repo, which does not install over a release.

### Running the prototype on a computer

    python3 prototype/emu.py <decrypted rootfs> <App.app>

The app's data container (Documents, Library, tmp) is kept per app under `~/.pocketpear/`
(`PP_DATA` moves it). Guest time is virtual, so a run is the same every time; set
`PP_REALTIME=1` to follow the host clock instead.

Debugging switches: `TRACE=1` (file system calls), `TRACE_SYS=1` (every call with its result),
`BREAK=addr,...` (`BREAK_CFSTR`, `BREAK_OBJ`, `BREAK_DUMP=addr[:words],...` say what to print
there, `BREAK_BT=n` prints a backtrace every nth hit, `BREAK_TRACE=1` turns on `TRACE_SYS` from
the first hit), `WATCH=addr` (writes to 8 bytes, by guest code or by the kernel), `TRACK_CF=1`,
`PP_TRACE_FROM=n` (trace from the nth call), `PP_HEARTBEAT=s` with `PP_BT_THREADS=frames`
(every thread's state and backtrace every s seconds), `BT_REQTHREADS=1` (who asks libdispatch
for worker threads). Frames are saved as PNGs to `PP_FRAMES` (default `/tmp/pocketpear-frames`)
every `PP_FRAME_EVERY` presents.

### History

Wipeout (iOS 6.1.4 rootfs, iPhone5,2) now launches like on a device: dyld, libSystem,
libdispatch, Foundation and the app's initialisers run, `UIApplicationMain` checks in its ports,
the backboard stand-in sends the GraphicsServices application-launch event (type 2000), UIKit
registers a render context with the CARenderServer stand-in, the app delegate's
`applicationDidFinishLaunching` runs, preferences are saved in the container, and the game's
Mono runtime loads `mscorlib` and the game's assemblies, OpenGL ES runs on the host GPU, and the
game draws its studio logos, title screen and full main menu (1136x640, multisampled) at 60
frames a second of guest time, and taps reach Unity's view. Core Animation commits arrive at the
render server stand-in but are not drawn (Unity draws everything itself). No sound yet.

Tapping "Play Wipeout!" and then "Yes" on the first-time dialog starts the audition: the 3D
tutorial course renders and the game asks for thumb input.

Touches are scripted for now: `PP_TOUCH="t:x,y;t:x,y>x2,y2"` taps (or drags) at guest time t
seconds, in the screen's portrait points (320x568), or with `PP_TOUCH_SPACE=frame` in the
saved frames' pixels (landscape right; `frame-left` for landscape left). For example
`PP_TOUCH_SPACE=frame PP_TOUCH="9:430,280;11:840,535"` reaches Wipeout's tutorial. They are sent as GraphicsServices hand events
(type 3001) carrying the app window's render context, as backboardd sends a finger. The game's
own log (NSLog, ASL, Unity's Debug.Log) is printed as `[log]` lines by a
`com.apple.system.logger` stand-in, and SpringBoard's `GSCapabilities` shared memory object
(`prototype/capabilities.py`) answers capability questions as an iPhone 5 would.

`CADisplayLink` is replaced (`prototype/displaylink.py`): without a display server there is no
vsync, so each tick borrows the main thread while its run loop waits in `mach_msg`, calls the
target, and puts the wait back. UIScreen and GraphicsServices are given an iPhone 5's screen
(640x1136 at 2x).

pthread mutexes, condition variables and rwlocks are implemented at the libsystem_c function
level (`prototype/hle.py`) rather than through the kernel's psynch calls. Threads switch only at
system calls (and every 512th call), because stopping Unicorn mid-instruction-stream loses the
Thumb IT-block state; `PP_SLICE=n` forces instruction-count slices anyway, and `PP_WATCHDOG`
(seconds) reports a thread that never makes a call that waits.


### Android app (`android/`)

A Kotlin app (package `com.hcode91.pocketpear`) that runs the prototype on the phone through
Chaquopy (Python 3.13), with Unicorn cross-built for arm64 and the phone's own OpenGL ES.
It is the same emulator as the desktop runs, so it is just as slow: a demo, not yet playable.
The fast native core (step 4) replaces it later.

- **Firmware**: *Import firmware (.zip)* takes a zip of an iPhone 5 iOS 6 or iOS 10.3.4 root filesystem
  (any folder level; it must contain
  `System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7s`). Symlinks are kept.
- **Games**: *Import game (.ipa)* takes a decrypted `.ipa`. Long-press a game to remove it.
- **Playing**: frames are shown as they are presented; touches go to the game live. Each run
  is its own process (`:game`), so Back ends it cleanly. The full log of a run is
  `files/run.log` in the app's storage.

Building: GitHub Actions (`.github/workflows/android.yml`) builds `app-debug.apk` on every push
to `main` (artifact *PocketPear-apk*). Locally: `android/build-unicorn.sh <ndk>` once (builds
`libunicorn.so` and copies Unicorn's Python binding), then `./gradlew assembleDebug` in
`android/`. The APK is signed with a fixed key in the repo, so new builds install over old ones.

### Importing firmware

The firmware button takes the iPhone 5 (iOS 6 or iOS 10.3.4) root filesystem as you have it: a decrypted
`.dmg` (UDIF, or a bare HFS+ image), a `.zip` holding the `.dmg` or the root folder, or the split
parts of either (`.001`, `.002`, ...) picked together. The app reads the HFS+ volume itself
(compressed files and absolute symlinks included), so nothing needs unpacking first. A zipped
`.dmg` that is compressed inside the zip is unpacked to the app's cache first, which needs about
1 GB free for a moment.
