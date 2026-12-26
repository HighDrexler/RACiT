# RACiT for Android

Four Ratchet & Clank games, recompiled for 64-bit ARM Android (arm64-v8a, Vulkan), in one app:

| Game | Your copy | Source |
|---|---|---|
| A Crack in Time | USA disc `BCUS98124` | this folder |
| Into the Nexus | USA disc `BCUS99245` | `nexus/` |
| Tools of Destruction | USA disc `BCUS98127` | `tod/` |
| Quest for Booty | USA PlayStation Store `NPUA80145` | `qfb/` |

This branch is source only. No game data is included, and none ever will be: you need your own
legally dumped copies. The app has only been tried on an AYN Thor. Into the Nexus is new in 0.5 and
the slowest of the four: expect frame-rate dips in busy scenes.

## Install

1. Download the `.apk` of the newest Android release (its tag starts with `android-v`) from the Releases
   page and open it on the device. Android asks you to allow installs from the app you opened it with. It
   installs over an older RACiT and keeps saves. From 0.5 on, the app also looks for a new version itself and
   offers to install it.
2. Put your own game folder (the one holding `PS3_GAME`) or its `.iso` on the device's storage.
3. Open RACiT, pick the game in the bar at the top, then **Game files**: import the game and
   **Add EBOOT.elf**, the game's `EBOOT.BIN` decrypted with RPCS3 (Utilities > Decrypt PS3 Binaries).
4. Pick a graphics preset, run **Shaders > Prepare shaders** once where the game has it, and play.

## Graphics startup

RACiT requires a working Vulkan driver and the Vulkan features reported in the game log. If graphics fail to start, open **Diagnostics > Last game log** and share the first `[RSX vulkan]` failure with your device model and Android version. If the game reports an allocation failure, try the **Low** graphics preset once and compare the log. A device with no usable Vulkan driver needs a compatible system driver or another device to run this build.

## Build

On Windows, with Git Bash, Python 3.12, and one folder holding `android-ndk-r29`,
`android-sdk`, `gradle-8.13` and `jdk-17.0.20.1+1`.

```bash
bash scripts/setup_android.sh nexus tod qfb
```

fetches the pinned sources and applies the Android changes for the games you name (A Crack in Time
always). Each game is lifted from your own decrypted program and built into its own library; the app
loads the one you play.

### A Crack in Time (`libmain.so`) and the app

Put `input/EBOOT.ELF` and `input/libsre.prx` in place first.

```bash
RACACIT_SPU_FXBLOCKS=0 RACACIT_SPU_STFUSE=0 PY="$PWD/tools/venv/Scripts/python -I" SKIP_DESKTOP=1 bash scripts/pipeline.sh
tools/venv/Scripts/python -I scripts/android_spu_fast.py
tools/venv/Scripts/python -I scripts/android_spu_fast2.py
tools/venv/Scripts/python -I scripts/upgrade-vmx-permute.py
tools/venv/Scripts/python -I scripts/ppu_nan_first.py
tools/venv/Scripts/python -I scripts/android_native_cull.py
powershell -File scripts/build-android.ps1 -ToolchainsRoot <toolchains folder> -PythonExecutable "$PWD/tools/venv/Scripts/python.exe"
```

The releases also hold `game/shader_seed.bin`, a list of the game's shaders that are made ready at the first
start. It comes from the game and is not here; the build works without it.

This builds `libmain.so` and packages the app with every library that is in
`android/app/src/main/jniLibs/arm64-v8a`. Put the other games' stripped libraries there and run it
again with `-PackageOnly`.

### Into the Nexus (`libnexus.so`)

Lift it in `nexus/` with `scripts/pipeline.sh` (as on the `main-nexus` branch; your program in
`nexus/input/EBOOT.ELF`), move `game/src/recomp` to `out/lift_src`, then convert it to ARM and build:

```bash
python -I scripts/android/arm64_lift.py out/lift_src game/src/recomp
NEXUS_TOOLCHAINS=<toolchains folder> NEXUS_HOSTTOOLS=<folder with cmake/ and ninja.exe> python -I scripts/android/build_native.py --state <build folder>
```

Copy `<build folder>/native/game/libmain.so`, stripped, to `libnexus.so`. The releases also use the
speed passes in `nexus/scripts/android` (`spu_*.py`, `ppu_*.py`; each says at its top how to run it)
and a recorded profile, which comes from the game and is not here.

### Tools of Destruction (`libtod.so`) and Quest for Booty (`libqfb.so`)

Lift with `tools/lift_ppu.ps1` and `tools/lift_spu.ps1` in `tod/` or `qfb/`, then run
`android/build-tod-android.ps1` or `android/build-qfb-android.ps1`; their first lines list the
folders they need. Both are based on TeRo17's
[Tools of Destruction Recompiled](https://github.com/Re-TeRo17/ratchet-tod-recomp) (MIT).

### Notes

The two `RACACIT_SPU_*=0` switches lift the SPU code in the form the Android runtime is written for
(the Windows lift's float blocks and store fusing are left out). `android_spu_fast.py`,
`android_spu_fast2.py`, `ppu_nan_first.py` and `android_native_cull.py` are the Android speed passes over the lifted code;
each leaves a module it has already done alone. The released APKs' lifted code also carries a few
profile-picked SPU register caches (`android_spu_fast.py --regcache`) and `ctx __restrict` on the
PPU functions, which this recipe does not add: a build from it runs the same game.

The APK lands in `artifacts/`. The first build makes its own signing key
(`android/racit-independent.keystore`, never committed); an APK installs over another only when
both carry the same key.
