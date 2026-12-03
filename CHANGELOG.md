# Changelog

Each release's section becomes its notes on the releases page. Add the next version's section
here before releasing it (see *Releases* in the README).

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
  saves. Other apps (such as BacklogQuest) can start a game by name.
- A clean game screen: the log is written in the background, in full with **Detailed log** on.
