# Compile to Native

Static recompilation of old iPhone games (ARMv6/VFPv2 Mach-O executables) into native code.

- `recomp/` (Python): reads the game's executable and writes each of its functions as C.
  `recomp.py <executable> <out dir>`. `fuzz.py` checks the emitted C against Unicorn, instruction
  by instruction. `cpu.h` is the ABI between the game's code and the player.
- `runtime/` (C): the native player the compiled game runs on: guest memory, the C library,
  a small Objective-C runtime with the parts of Foundation, UIKit and EAGL the games use, OpenGL
  ES 1 (PVRTC textures decoded for GPUs without them), OpenAL, pthreads. `platform_android.c` is
  the Android host, `platform_desktop.c` a headless desktop one for testing.

On the phone (`android/app/src/main/python/native_build.py`): the recompiler runs in PocketPear's
Python, clang and lld (bundled, see `android/termux_toolchain.py`) compile and link the C against
`libppnative.so`, and `NativeGameActivity` runs the result. Nothing of the game leaves the phone.

## Desktop test run

```
make gen GAME=<path to the game's executable>
make
NATIVE_FRAMES=600 out/ppnative out/game.so <executable> <its .app folder> <a Documents folder>
```
`NATIVE_TOUCH`, `NATIVE_TILT`, `NATIVE_TYPE` and `NATIVE_SECONDS` script it (see platform_desktop.c);
frames go to /tmp/nf.
