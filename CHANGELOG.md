# Changelog

Each release's section becomes its notes on the releases page. Add the next version's section
here before releasing it (see *Releases* in the README).

## Unreleased

**Compile to Native**
- Games built for both older and newer iPhones (such as Prince of Persia Retro) are compiled from
  their older-iPhone code, which the compiler understands; they used to stop at once with
  "untranslated instruction". Games already compiled are compiled again on their next run.
- The native player now has the C++ library pieces older games call (text strings, sorted maps,
  lists, number formatting), and a few more system functions.

## 0.5.0-alpha

**Compile to Native** (experimental)
- Long-press a game and choose **Compile to Native**. PocketPear translates the game's iPhone code
  into code for your phone and compiles it there (a few minutes, once), so the game runs at full
  speed without the emulator. The game's files and the compiled code stay on your phone.
- The game's menu then switches between **Run: Native** and **Run: Emulator**.
- First game: Marble Blast Mobile. Others may not work yet: games that use parts of iOS the
  native player doesn't have yet stop with a message.
- The APK is larger: it now carries a compiler (clang) for the phone.
- Compiling a big game no longer crashes PocketPear. The translator kept every instruction of the
  game in memory at once, and a game with Thumb code (which it could not read yet) made that far
  worse: Battlefield: Bad Company 2 needed over 6 GB and Android closed the app. It now reads
  Thumb code and keeps only what it is writing, so Battlefield translates in seconds with about
  150 MB.
- Games written in C++ that import functions they define themselves (Battlefield has 20,000 of
  these) now use their own copies, as on the iPhone. Before, the native player ran out of room
  for them and stopped. Games compiled with an earlier build compile again on their next run.
- Compile to Native: games that start from a main window file (`NSMainNibFile`, common in
  2009-2011 games such as Glyder 2) now get their app delegate, window and first screen from it,
  as on the iPhone. Before, they sat on a black screen.
- Compile to Native: games built for iOS 3.1 and later had none of their class references
  (`NSObject` and every UIKit class) connected, because those are listed in a table the
  translator didn't read. They are now.
- Compile to Native: the float and double helpers old ARMv6 games use, and synthesized property
  setters, are now part of the native player.
- Compile to Native: the native player's messages now go to PocketPear's log (Help, then the
  run log), like the emulator's. Before, a native run left no log.
- Glyder 2 now plays natively: menus, the location map and flying a level, steered by tilting.
  This needed iPad screens (768x1024), game settings saved between runs, touch positions
  converted between views, Thumb code that jumps between functions and through switch tables,
  OpenGL buffers, fixed-point and paletted textures, and silent stand-ins for its sound session
  and music. Its sound effects and music play through OpenAL.
- Compile to Native: landscape games that keep a portrait screen and draw their picture on its
  side (Glyder 2, and iPad games in general) are now turned the right way up and fill the
  landscape screen, with taps turned to match. Before, the picture showed small, sideways or
  upside down.
- Compile to Native: a game's sound and music now pause when you leave the game and resume when
  you come back. Before, music kept playing in the background. The run log now says whether a
  sound device opened.
- Battlefield: Bad Company 2 now runs natively: title screen, menus, the intro cutscene and the
  first mission, with sound and touch controls. Its online parts (multiplayer, the store, news)
  find no network, as their servers are gone. Saving and loading a campaign aren't checked yet.
  This needed, among other things: the older main window file format, CADisplayLink, iOS's
  low-level audio output (played through OpenAL), real threads with semaphores and timed waits,
  dates, locales and number scanning, mutable dictionaries and data, and Thumb switch tables
  reached through linker branch islands.
- Compile to Native: games written for the iPhone's 8 texture units now draw correctly on GPUs with
  fewer (Adreno has 2 under OpenGL ES 1). Battlefield resets all 8, and on the phone the commands
  for units it doesn't have landed on unit 1 and wiped its texture: black foliage and smoke, a
  missing menu label, a black box over a HUD icon. Units above the GPU's count are now kept by the
  native player and not sent to the driver.
- Compile to Native: a deleted texture is freed at the end of the frame, so the GPU driver can't hand
  its name straight back for a new one while draws with the old one are still queued (Battlefield's
  HUD icon showed as a black box). The run log now names the GL call behind any GL error for the
  first five minutes, and the texture LOD bias call is skipped on GPUs that don't support it.
- Compile to Native: the run log now names the phone's GPU and driver, and any GL error the
  driver reports with the call that caused it.
- Compile to Native: a texture unit whose texture is incomplete is now switched off for the draw,
  as OpenGL ES says, instead of leaving it to the driver (some phone drivers draw black).
- Compile to Native: classes a game uses that the native player doesn't have yet are now empty
  stand-ins instead of nil, so the run log names every missing method.

**Games**
- Infinity Blade II gets past its black screen to its story and cutscenes, on iOS 10.3.4 and
  iOS 6 firmware (seen on the desktop test player):
  - Its movies (made with AVPlayer, which PocketPear didn't cover) play on the phone's player,
    and the game is told when each ends. Before, it waited for ever on its first movie. On
    iOS 10 the movie's status never changed at all, so the game is also told the movie is
    ready to play.
  - A thread that runs without stopping for a system call is now set aside after 50 ms so the
    others get a turn, as iOS does. Its loader polled for file reads another thread makes and,
    given the whole 20 s at a time, took many minutes to load.
  - A key the game stores in the keychain is no longer handed back as plain data the game then
    used as a key, which crashed it (its analytics library checking a signature).
- Infinity Blade II: shaders that set a global variable from a uniform (its light shafts) compile
  on Android. Apple's compiler allowed it; Android's drivers refused the shader ("Only consts can
  be used in a global initializer"). The setting now happens at the start of `main()` instead,
  also for globals typed with a `#define`d name (Unreal's `half4`) or marked `const`.
- The screen turns to the shape of the game's picture, so a portrait game (1 vs 100) fills a
  portrait screen instead of showing small in the middle of a landscape one. While a movie plays
  the screen stays landscape, as movies were on the iPhone. The run log says the size the game draws
  at and how it is turned.
- Asphalt 4 is shown turned to landscape (it waits for the phone to be turned, which PocketPear
  doesn't report), clockwise.
- Games whose app holds code for several iPhone CPUs (a "universal" app) start again instead of
  stopping at once with `AssertionError: 0xbebafeca`. PocketPear now runs the code an iPhone 5
  would pick (armv7s, then armv7, then armv6).
- Games made only for 64-bit iPhones (iPhone 5s and later) can't run in PocketPear, which emulates
  32-bit iPhones. Importing one now says so instead of installing it, and one already installed
  says so when started (it showed `AssertionError: 0xfeedfacf`).
- iOS 10: games can create folders and open files the way iOS 10's own code does (`mkdirat`,
  `openat`, `guarded_open_np`). Before, those calls failed, so caches and databases inside the
  game's Library folder couldn't be made (seen with Infinity Blade II).
- **Battlefield: Bad Company 2** shows its menus with real text on the iOS 10.3.4 system files
  (it showed random characters). Three things were wrong, two of them for every game:
  - iOS 10 games were told the screen was not Retina (scale 1), because PocketPear set the
    screen's scale at the place iOS 6 keeps it; on iOS 10 that spot holds something else. Games
    now get the iPhone 5's real scale of 2, as on iOS 6. Retina games such as Wipeout now draw at
    full resolution on iOS 10 too, which is sharper but more work for the phone.
  - Older games shown letterboxed (made before the iPhone 5) were given a 320x568 app area on
    iOS 10 instead of 320x480.
  - The game keeps using memory after it has moved it with `realloc`. Old iPhone software left
    that memory alone; iOS 10 reuses it at once. For games made for the first iPhones (armv6
    only) on iOS 7 or later, PocketPear now keeps moved memory for a while before releasing it.

## 0.4.0-alpha

**Compile to Native (experimental)**
- Long-press a game and pick **Compile to Native** to turn its code into a native Android build on
  your phone, then choose **Run: Native** or **Run: Emulator**. A compiled game runs much faster
  than in the emulator.
- Only works for a few games so far: **Marble Blast Mobile** is the one known to work. Games whose
  code PocketPear can't recompile yet (Putt-Putt Golf HD, Wipeout, Resident Evil: Degeneration,
  WWE SmackDown vs. Raw 2010) say so and keep running in the emulator.
- Compiling takes a while (several minutes for Marble Blast) and is done once per game.

**Games**
- **3D Rollercoaster Rush New York** (iDC Loop New York) reaches its menus, career map and rides.
  Its menus are no longer squashed: iOS 8+ landscape games now get a landscape screen, and touches
  follow it.
- **1 vs 100** reaches its title screen, main menu and name entry. Games' sound (OpenAL) no longer
  fails to start on iOS 10, and games that ask for the device's identifier get one.
- Games that make code at run time (block-based callbacks on iOS 10) no longer crash.
- A game that passes a bad address to the system gets an error back instead of stopping the
  emulator.

**Speed**
- Faster OpenGL ES 1 drawing and faster system calls: Marble Blast's menus run about 40% faster on
  the test machine.

## 0.3.0-alpha

**iOS 10 firmware**
- PocketPear now also runs on an iPhone 5 iOS 10.3.4 (build 14G61) root filesystem, imported the
  same way as iOS 6. Wipeout, Resident Evil: Degeneration, WWE SmackDown vs. Raw 2010, Putt-Putt
  Golf HD and Marble Blast Mobile reach play on it. iOS 6 works as before.
- Games are shown in the orientation their own settings ask for, and touches follow it (landscape
  either way round).

**Controls**
- **Tilt:** games that steer by tilting the iPhone read your phone's accelerometer. Hold the
  phone the way you want to play when a level starts.
- **Typing:** when a game asks for text, your phone's keyboard comes up. Typing, backspace and
  Done go to the game; the iPhone's own keyboard isn't drawn. Tap the game to bring the keyboard
  back if you close it too early.

**Fixes**
- Text drawn one letter at a time (Marble Blast's menus) no longer shows only the first letter.
- A game that frees its first picture view (Marble Blast) no longer crashes.
- Old games that free an object themselves no longer crash on iOS 10 (Resident Evil).
- Much less memory: the system library file is no longer read into memory whole, and its list of
  names takes about a fifth of the space.

## 0.2.0-alpha

- A phone-style home screen: games as icons over a wallpaper, a dock with Firmware, Add Game,
  Saves and Help, and alerts and menus in the same style. Help holds the log, the Detailed Log
  setting, Report a Problem and About.
- Games made only for the iPad run as on an iPad 2 (1024x768) instead of showing a corner of
  their picture. Putt-Putt Golf HD is the first iPad game tested and known to work.
- A keychain for games: login tokens and passwords a game stores are kept per game in its save
  folder (`Library/Keychains`). Games that stopped when the keychain was missing, such as those
  using OpenFeint (Putt-Putt Golf HD), get past start-up.

## 0.1.0-alpha

The first public release of PocketPear. An alpha: few games work, most run slowly, and crashes
are expected.

- Runs iOS 6 games with Apple's own frameworks, taken from an iPhone 5 iOS 6 firmware image you
  supply. No Apple software is included.
- Known to reach play: Wipeout, BioShock, WWE SmackDown vs. Raw 2010, Resident Evil:
  Degeneration and N.O.V.A.
- CPU on a JIT (dynarmic), OpenGL ES 1 and 2 on the phone's GPU, multi-touch, the games' own
  movies, and saves kept in `Internal storage/PocketPear`.
- Imports firmware straight from a decrypted `.dmg`, a `.zip` or split parts, and games from
  decrypted `.ipa` files.
- Per game: real-time or slow-motion speed, turning the picture, home-screen shortcuts, clearing
  saves.
- A clean game screen: the log is written in the background, in full with **Detailed log** on.
