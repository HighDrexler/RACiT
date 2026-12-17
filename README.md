# RACiT: Quest for Booty

Ratchet & Clank Future: Quest for Booty, recompiled for Windows. It is played from the RACiT
launcher, next to A Crack in Time, Into the Nexus and Tools of Destruction. This branch is source
only. No game data is included, and none ever will be: you need your own legally dumped copy.

Two releases work, each with its own program:

| Release | Title ID | Version |
|---|---|---|
| USA, PlayStation Store (the main one; there was no USA disc) | `NPUA80145` | 1.00 |
| Europe, disc | `BCES00301` | 1.01 |

## Install

1. Download a RACiT launcher release that includes Quest for Booty from the Releases page, and
   unzip it anywhere.
2. Open `RaCACiT Launcher.exe` and pick **Quest for Booty** in the game bar on the left.
3. **Set up the game**: pick your game folder (USA: the one with `PARAM.SFO` and `USRDIR`; Europe:
   the disc's `.iso` or `PS3_GAME\USRDIR`), then add `EBOOT.elf`, the game's `EBOOT.BIN` decrypted
   with RPCS3 (Utilities > Decrypt PS3 Binaries).
4. Press Play.

## Build

Windows 10 or 11, with:

- Visual Studio 2022 or its Build Tools ("Desktop development with C++"), and
  [LLVM](https://releases.llvm.org) for `clang-cl`
- CMake 3.20 or newer, Ninja, git, Python 3.11 or newer
- [vcpkg](https://vcpkg.io) in `C:\vcpkg` (or set `VCPKG_ROOT`) with
  `vcpkg install zlib:x64-windows sdl2:x64-windows`

Put your decrypted program in `elf\NPUA80145\EBOOT.ELF` (or `elf\BCES00301\EBOOT.ELF`), then in
PowerShell:

```powershell
git clone -b main-qfb --recurse-submodules https://github.com/HighDrexler/RACiT.git
cd RACiT
git -C ps3recomp apply --ignore-whitespace ../patches/ps3recomp-qfb.patch
python -m venv .venv
.venv\Scripts\pip install -r ps3recomp\requirements.txt
powershell -ExecutionPolicy Bypass -File tools\lift_ppu.ps1
powershell -ExecutionPolicy Bypass -File tools\lift_spu.ps1
tools\build_win.bat
```

This gives you `build\NPUA80145\qfb.exe`. For the European disc, run `lift_ppu.ps1` with
`-Release BCES00301` and set `QFB_RELEASE=BCES00301` before `build_win.bat`.

To play it, put it in the launcher's `qfb\builds\v<number>\` folder as `qfb_NPUA80145.exe` (or
`qfb_BCES00301.exe`), with `SDL2.dll`, `libz.dll` and a `version.txt` holding that number.

### Faster fights

Some of the game's SPU code only appears in memory while it runs, so the steps above miss it and it
runs in a slow interpreter. Releases have those parts compiled. They come from the game, so they are
not here. To make your own: create an empty `spu_dumps` folder, play some fights with the environment
variable `SPU_DUMP_UNLIFTED` set to its full path, then run

```powershell
.venv\Scripts\python -I tools\lift_dynovl.py --dumps spu_dumps --out spu --max-variants 1
```

and build again. Releases also come with a list of shaders to prepare before the game starts;
your own build makes its list as you play.

## Credits and licence

RACiT's own original port, by HighDrexler. It uses code from
[Tools of Destruction Recompiled](https://github.com/Re-TeRo17/ratchet-tod-recomp) by TeRo17 and
contributors, and runs on the [ps3recomp](https://github.com/sp00nznet/ps3recomp) runtime.
MIT licensed (`LICENSE`). The runtime's ATRAC3 decoder is LGPL-2.1-or-later; everything used is
listed in `THIRD_PARTY_NOTICES.txt`.
