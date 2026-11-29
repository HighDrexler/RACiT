# Building RACiT

For forks and mods. Players only need the launcher from the Releases page.

This repository holds source only. No game code or assets are included, and the build
generates its C code from your own legally dumped copy of the game.

## You need

- Windows, Git Bash, git, Python 3.12 and Rust (https://rustup.rs) for the build tools under `rust/`
- About 32 GB of RAM for the default build (`-j6` below; lower it on less)
- From your own console and disc (`BCUS98124`), in `input/`:
  - `input/EBOOT.ELF`: the decrypted game executable
  - `input/libsre.prx`: decrypted from `dev_flash/sys/external/libsre.sprx`, for example with RPCS3

## Build

Run these from the repository root in Git Bash.

```bash
# 1. The toolchain and libraries, at the versions releases use, into tools/
bash scripts/setup_windows.sh

# 2. Generate the game's C code into game/src/recomp and game/spu
PY="$PWD/tools/venv/Scripts/python -I" SKIP_DESKTOP=1 bash scripts/pipeline.sh

# 3. Compile (about 10 minutes from scratch)
export PATH="$PWD/tools/venv/Scripts:$PATH"
cmake -S windows -B game/build-win -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/windows/toolchain/zig-windows.cmake" \
  -DSDL2_DIR="$PWD/tools/sdl2-win/lib/cmake/SDL2" \
  -DPython3_EXECUTABLE="$PWD/tools/venv/Scripts/python.exe"
cmake --build game/build-win -j6

# 3b. Optional: the older-CPU build (no AVX2: Sandy/Ivy Bridge, AMD FX), RaCACiT_compat.exe
cmake -S windows -B game/build-win-compat -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/windows/toolchain/zig-windows.cmake" \
  -DSDL2_DIR="$PWD/tools/sdl2-win/lib/cmake/SDL2" \
  -DPython3_EXECUTABLE="$PWD/tools/venv/Scripts/python.exe" -DRACACIT_CPU_COMPAT=ON
cmake --build game/build-win-compat -j6

# 4. The launcher
bash launcher/build.sh
```

This gives you `game/build-win/game/RaCACiT.exe` and `launcher/build/RaCACiT Launcher.exe`.

## The European disc (`BCES00511`)

The sources stay written for `BCUS98124`. For the European disc the build makes a converted
copy of them in `build/BCES00511/`, using the address map in `versions/BCES00511/addr_map.tsv`.
Steps 1 to 4 above are not affected, and the two builds do not share generated code.

You need, from your own console and disc, in `input/BCES00511/`:

- `EBOOT.ELF`: the decrypted game executable of `BCES00511`, version 1.00
- `libsre.prx`: the same file as for the USA build

```bash
bash scripts/setup_windows.sh                 # if you have not built yet
bash scripts/build_version.sh BCES00511
```

This gives you `build/BCES00511/RaCACiT_BCES00511.exe` and the older-processor
`RaCACiT_BCES00511_compat.exe` (`NO_COMPAT=1` skips it). Put them in the same `builds\v<number>\`
folder as `RaCACiT.exe`; the launcher starts the program of the disc it finds.

**Changing the game code:** keep writing `BCUS98124` addresses. `scripts/retarget.py` converts
them when it copies the sources. With the USA `input/EBOOT.ELF` present it also checks every
converted code address against both executables and stops on a mismatch; without it, it warns
about any address the map does not have. In the copy, `patch-lift` stops the build if a hook
does not land: add a new hook's name to `REQUIRED_HOOKS` in `retarget.py`. Code mods hook US
addresses, so the European build does not load them.

## Run your build

Put the exe in a launcher's `builds\v<number>\` folder, next to a `version.txt` holding that
number (and `RaCACiT_compat.exe` beside it, if you built one: the launcher starts it on
processors without AVX2, or when Settings > Performance > Game build says so). Play starts the newest build. Settings, saves and `log.txt` live in the launcher's
`data\` folder.

## macOS Apple Silicon build

Use Xcode Command Line Tools, Python 3.12 or later, Rust (rustup or Homebrew), CMake with Make or Ninja, SDL2, zlib,
Vulkan headers, the Vulkan loader, MoltenVK, glslang and SPIRV-Cross. The Vulkan
SDK and package-manager installations can supply these libraries. Pass their
installation prefixes through `CMAKE_PREFIX_PATH` when CMake needs help finding
them. CMake discovers the loader library and SDL uses that same library.

The ordinary pipeline lifts the NA disc executable and builds the game for the
host architecture. Supply the same private `input/EBOOT.ELF` and
`input/libsre.prx` described above, plus the complete decrypted disc directory
containing `PS3_GAME` for play. The launcher builds for macOS too (below).

```bash
# Prepare the pinned ps3recomp runtime with this repository's runtime patch.
bash mac/setup_macos.sh

# Build through the normal pipeline. Two workers limit peak memory use.
PY="python3 -I" CMAKE_BUILD_PARALLEL_LEVEL=2 CMAKE_GENERATOR="Unix Makefiles" \
  bash scripts/pipeline.sh
```

`BUILD_DIR` selects an external build directory. `CMAKE_GENERATOR` selects Make
or Ninja, whose default is retained when the variable is unset.
`PS3RECOMP_VULKAN_INCLUDE_DIR`
selects Vulkan headers explicitly. `PS3RECOMP_VULKAN_LIBRARY` overrides the
discovered loader at run time. The loader's normal `VK_DRIVER_FILES` setting can
select an installed MoltenVK ICD when needed.

Run from the repository root with the disc directory and a persistent data
directory selected explicitly.

```bash
mkdir -p user-data
export PS3_VFS_ROOT="/path/to/decrypted-disc-directory"
export PS3_HDD0_ROOT="$PWD/user-data/hdd0"
export RACACIT_SETTINGS_FILE="$PWD/user-data/settings.txt"
export RSX_SHADER_CACHE="$PWD/user-data/shaders.bin"
export RSX_PIPELINE_CACHE="$PWD/user-data/pipelines.bin"
export RSX_PIPELINE_LIST="$PWD/user-data/pipeline-list.bin"
game/build/RaCACiTRecomp "$PWD/input/EBOOT.ELF"
```

The Apple Vulkan entry point starts the window on the process main thread and
runs guest code on its own large-stack thread. It defaults to safe MoltenVK
shader math and synchronous pipelines to preserve complete rendering passes.
`PS3RECOMP_VK_WINDOW=0` selects the existing offscreen mode. Save progress through
the game's normal save/checkpoint system before closing the window.

### macOS launcher and release

The launcher is the same program as on Windows (`launcher/src`; the Mac parts are in
`mac/launcher` and behind `#ifdef __APPLE__`): an SDL window drawn with CoreGraphics
and CoreText. It needs the Xcode command line tools and Homebrew's `sdl2` (sdl2-compat
with SDL3), `vulkan-loader` and `molten-vk`.

```bash
# RaCACiT Launcher.app -> launcher/build/ (SDL inside it, ad-hoc signed)
bash mac/build_launcher.sh
# A release folder and zip -> out/macos/: the .app, builds/v<N>/RaCACiT (the game build
# above) with its libraries in builds/v<N>/lib (Vulkan loader, MoltenVK and its ICD
# file, SDL2/SDL3, glslang, SPIRV-Tools), README.txt and mods/. Nothing loads from Homebrew.
bash mac/package_macos.sh --version <N>
```

Players open the `.app` once with System Settings > Privacy & Security > Open Anyway
(the Mac counterpart of SmartScreen's "Run anyway"); the launcher then sets up the game
exactly as on Windows. Play passes the build the same environment the Windows launcher
does, plus `PS3_VFS_ROOT`, `PS3RECOMP_VULKAN_LIBRARY` and `VK_DRIVER_FILES` for the
bundled loader and MoltenVK, and writes its output to `data/log.txt`. Homebrew's
libraries carry the macOS version they were built on as their minimum (the script lists
them); build SDL, MoltenVK and the loader with `MACOSX_DEPLOYMENT_TARGET` set for a
release that runs on older macOS. The launcher's binary
(`RaCACiT Launcher.app/Contents/MacOS/RaCACiT Launcher`) with `--snapshot <dir>`, and
optionally `--root <folder>`, draws every screen to PNGs with no window.

## Android build

An arm64 APK, built on macOS, Linux or Windows from the same lift as the desktop game: run `scripts/pipeline.sh` first (it writes `game/src/recomp`, `game/spu` and `game/prx`). You also need the Android SDK with build-tools, an NDK (the newest one installed is used), CMake, Ninja, Python 3 and JDK 17 or newer.

```bash
cargo build --release --manifest-path rust/racit-lift/Cargo.toml --bin android-build
# The Android runtime (tools/ps3recomp-android: the desktop pin and patch with
# patches/ps3recomp-android.patch on top), SDL2 with patches/sdl2-android.patch, glslang,
# Vulkan-Headers and zlib, into tools/.
rust/racit-lift/target/release/android-build setup
# libmain.so, the APK, its signature and checks -> build-android/artifacts/
rust/racit-lift/target/release/android-build build --jobs 4
```

The options are listed at the top of `rust/racit-lift/src/bin/android-build.rs`: `--lift DIR` takes the lift from another checkout, `--app-id ID` builds a copy that installs beside another instead of over it, `--keystore FILE` signs with your own key. The first build makes `android/racit-independent.keystore` (never committed). An APK installs over another only when both carry the same key.

The Android runtime is kept as a patch over the desktop one, so a desktop build never sees it. To change it, edit `tools/ps3recomp-android`, then `android-build patch` writes `patches/ps3recomp-android.patch` again (everything there the desktop patch does not already change). When the desktop patch changes, `android-build setup` puts both in afresh, and an Android patch that no longer applies says so there.

## Linux windowed Vulkan startup

For a Linux build configured with Vulkan, launch with `PS3RECOMP_VK_WINDOW=1` to request a window. A failed windowed launch exits with the renderer error in the terminal. Share the `[RSX vulkan]` lines and the output of `vulkaninfo --summary` from the same session. Driver enumeration can succeed even when the game cannot open a window in the current session.

If the GPU lacks a usable Vulkan driver, Mesa Lavapipe provides a CPU Vulkan device. To try it, install the matching Mesa Vulkan driver for your distribution and point `VK_DRIVER_FILES` at its Lavapipe manifest for that invocation. The game still needs a working Vulkan loader and a graphical session for a window. CPU rendering may be too slow for gameplay.

## Where things are

| Path | What it is |
| --- | --- |
| `game/` | The port: startup, hooks into the game's code, Discord, button prompts |
| `patches/ps3recomp-0001-racacit-runtime-fixes.patch` | All changes to the [ps3recomp](https://github.com/sp00nznet/ps3recomp) runtime: renderer, audio, SPU, input |
| `patches/ps3recomp-android.patch` | The Android runtime, on top of the desktop patch (`android-build patch` writes it) |
| `android/` | The Android app: Java launcher, Gradle project, and the native build that makes `libmain.so` |
| `launcher/` | The launcher, with built-in mods in `launcher/mods/` |
| `scripts/` | The lifting pipeline and its fixes to the generated code |
| `windows/` | The Windows build and the zig toolchain files |
| `mac/` | Everything macOS-only: setup, the launcher's Mac parts and build, the release packaging, the link order file |
| `versions/` | Per-version data: profiles, and update 1.20's hooks, addresses and SPU payloads |

**Changing the runtime:** start with the pinned checkout and keep its line endings. After editing, mark each new file with `git add -N` and save the patch from the repository root.

```bash
git -C tools/ps3recomp -c core.autocrlf=false -c core.eol=lf diff --binary HEAD \
  > patches/ps3recomp-0001-racacit-runtime-fixes.patch
```

Keep the diff's end-of-file markers. Ignoring carriage returns at line ends can
hide that a file in the pinned revision lacks a final newline. The patch then
joins the first added line to the end of the preceding line on some Git versions.

**Hot code lists:** `game/hot_*` only group frequently used code together in the exe for speed.
They can go stale after big changes without breaking anything. `scripts/dev/hot_funcs.py` regenerates them.

**Mods:** see `launcher/mods/dualsense_plus/mod.json` for the format.

## Game versions and updates

Generation fingerprints the decrypted `EBOOT.ELF` before creating output or applying address-specific hooks. `versions/profiles.json` identifies a region and executable version separately. A title ID alone does not identify the update's address layout.

```bash
# Identify and validate the input without generating code.
cargo run -q --release --manifest-path rust/racit-lift/Cargo.toml --bin patch-lift -- --check-profile input/EBOOT.ELF
# Optionally require an exact version during the normal pipeline.
RACACIT_GAME_PROFILE=BCUS98124-1.00 PY="$PWD/tools/venv/Scripts/python -I" SKIP_DESKTOP=1 bash scripts/pipeline.sh
```

The repository root builds the **BCUS98124 disc 1.00** layout. **BCES00511 disc 1.00** is built from a converted copy (see "The European disc" above): given to the root pipeline, it stops and says so. **BCUS98124 update 1.20** builds into its own tree (below). Unknown executables and explicit profile mismatches stop before generation. There is no force option that applies another version's hooks.

The European disc fingerprint was checked against a decrypted original executable, as were both NA ones. Enabling another version needs its own complete hook/data/SPU mappings, separate generated/build outputs, launcher selection, and runtime/save checks. Do not infer an address offset from a neighbouring function: updates can change function bodies and data layouts.

### Update 1.20 (`BCUS98124` 1.20, public PRs #37, #59, #67)

Give the pipeline the decrypted update executable (`USRDIR/EBOOT.BIN` of the installed update):

```bash
LIBSRE="$PWD/input/libsre.prx" PY="$PWD/tools/venv/Scripts/python -I" bash scripts/pipeline.sh /path/to/update120/EBOOT.ELF
```

The update gets a tree of its own, `out/BCUS98124-1.20/` (`recomp/`, `spu/`, `prx/`, `host/`,
`build/`), so it never overwrites the disc's `game/src/recomp` and `game/spu`. Its hooks,
function and data addresses and SPU payloads are in `versions/` (see `versions/README.md`);
each hook checks the function's fingerprint before it edits it.

On Windows, generate the update with `SKIP_DESKTOP=1`, then configure from `windows/`
using the release toolchain. Use a fresh build directory for each game version and CPU target.

```bash
update_elf="/path/to/update120/EBOOT.ELF"
export PATH="$PWD/tools/venv/Scripts:$PATH"
PY="python -I" SKIP_DESKTOP=1 bash scripts/pipeline.sh "$update_elf"
cmake -S windows -B game/build-win-u120 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/windows/toolchain/zig-windows.cmake" \
  -DPython3_EXECUTABLE="$PWD/tools/venv/Scripts/python.exe" \
  -DRACACIT_GAME_PROFILE=BCUS98124-1.20 -DRACACIT_ELF="$update_elf"
cmake --build game/build-win-u120 --parallel 2
```

For Windows packaging, put the update's `RaCACiT.exe` and `RaCACiT_compat.exe` in
`builds/vN-u120` alongside the disc's `builds/vN`. Build the compat executable in its own
directory with `-DRACACIT_CPU_COMPAT=ON`. For macOS, pass the update executable to
`mac/package_macos.sh --game120`. Use the next game build number after the one already shipped.
The launcher selects 1.20 when the USA disc, matching update files, and update build are present.

On Linux the game runs directly from its build. Build both versions through `scripts/pipeline.sh`
with their respective EBOOTs and the same pinned, patched runtime. Provide SDL2, zlib, Vulkan
headers and loader, and glslang from your distribution. For 1.00, point `PS3_VFS_ROOT` at the
folder containing the disc's `PS3_GAME`, and set `PS3_HDD0_ROOT` to its writable installed-data
folder. For 1.20, use the same disc root and a separate writable installed-data folder containing
`game/BCUS98124/PARAM.SFO` and `game/BCUS98124/USRDIR` from your installed update. Set
`PS3_UPDATE_PARAM_SFO` to that installed metadata file and `PS3_HDD0_HOME_ROOT` to the 1.00
HDD folder's `home` directory to share saves. Pass the respective decrypted EBOOT to each binary.

Both Linux versions load and save in-game settings in `$XDG_CONFIG_HOME/racit/settings.txt`
(`~/.config/racit/settings.txt` by default). Set `RACACIT_SETTINGS_FILE` to use a different
file, or set it to an empty value to disable settings persistence for that run. The file
loads `RACACIT_` settings, including key bindings and mouse sensitivity. Explicit
environment values take precedence.

## Keyboard menu artwork

Prepare a separate archive from your own game dump with `python scripts/prepare_menu_keycaps.py ORIGINAL_GLOBAL_CACHED.PSARC PREPARED_GLOBAL_CACHED.PSARC`. The output directory must exist. The tool checks the bundled menu source and compiled actions, preserves the original archive, and records a receipt beside the prepared file. Repeating the command verifies and reuses the matching output. A changed input or output requires a fresh output path.

Or let the game do it, which it does by default on Windows, macOS and Linux (`RACACIT_MENU_KEYCAPS=0` in the environment or the settings file turns it off; Android needs `RACACIT_MENU_KEYCAPS=1`): with no `RACACIT_MENU_ARCHIVE`, the game prepares the same archive the first time it opens `global_cached.psarc` and keeps it in a `menu-keycaps` folder next to the settings file, reusing it while the original's size and time are unchanged. It takes about half a second and needs as much free space as the original (about 220 MB).

Set `RACACIT_MENU_ARCHIVE` to the prepared file when running the player through its usual entry point. The player validates the archive header before booting the guest and redirects read-only opens of `packed/game/global_cached.psarc`. Original stat, installation and write paths retain the owner's game files. Leave the variable unset to use the original archive.

The menu hooks support BCUS98124 NA disc 1.00 and update 1.20. The bundled action payload contains only the adjacent owned AS2 source compiled into AVM1 actions. Game artwork and movies are supplied by the owner's archive.
