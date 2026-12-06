# Changelog

Each release's section becomes its notes on the releases page. Add the next version's section
here before releasing it (see *Releases* in the README).

## Unreleased

**Compile to Native** (experimental)
- Long-press a game and choose **Compile to Native**. PocketPear translates the game's iPhone code
  into code for your phone and compiles it there (a few minutes, once), so the game runs at full
  speed without the emulator. The game's files and the compiled code stay on your phone.
- The game's menu then switches between **Run: Native** and **Run: Emulator**.
- First game: Marble Blast Mobile. Others may not work yet: games that use parts of iOS the
  native player doesn't have yet stop with a message.
- The APK is larger: it now carries a compiler (clang) for the phone.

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
