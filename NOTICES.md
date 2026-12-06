# Third-party software in PocketPear

PocketPear as a whole is distributed under the GNU General Public License, version 2 or later
([LICENSE](LICENSE)). The APK includes these components, each under its own licence:

| Component | Licence | Source |
| --- | --- | --- |
| Unicorn CPU emulator 2.1.4 | GPL-2.0 | https://github.com/unicorn-engine/unicorn |
| dynarmic (azahar-emu fork) | 0BSD | https://github.com/azahar-emu/dynarmic |
| Chaquopy (Python for Android) | MIT | https://github.com/chaquo/chaquopy |
| Python 3.13 | Python Software Foundation License | https://www.python.org |
| NumPy | BSD-3-Clause | https://github.com/numpy/numpy |
| Pillow | HPND (MIT-CMU) | https://github.com/python-pillow/Pillow |
| AndroidX / Kotlin standard library | Apache-2.0 | https://developer.android.com, https://kotlinlang.org |
| clang and lld (LLVM), Termux's Android builds, for Compile to Native | Apache-2.0 WITH LLVM-exception | https://github.com/llvm/llvm-project, https://github.com/termux/termux-packages |
| libc++, zlib, zstd, libxml2, libffi, libiconv (needed by clang, from Termux) | Apache-2.0 WITH LLVM-exception, Zlib, BSD-3-Clause, MIT, MIT, LGPL-2.1 | https://github.com/termux/termux-packages |
| OpenAL Soft 1.24.1 (a shared library) | LGPL-2.0-or-later | https://github.com/kcat/openal-soft |

dynarmic's own bundled libraries (fmt, mcl, oaknut and others) keep their licences, as listed in
its source.

No Apple software is included. The firmware and games a player imports stay on their phone.
