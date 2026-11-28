#!/usr/bin/env bash
# Ratchet & Clank: A Crack in Time — static recompilation pipeline.
#
# Usage: scripts/pipeline.sh [path/to/EBOOT.ELF]
# Default input is input/EBOOT.ELF (your own decrypted dump).
#
# Stages:
#   1. ppu_loader       -> out/<profile>/  (function table, imports, image)
#   2. ghidra (optional)-> analysis/ghidra/  (names, only if Ghidra output exists)
#   3. ppu_lifter       -> out/<profile>/recomp/
#   4. SPU extract+lift -> out/<profile>/spu/<image>/spu_recomp.c
#   5. desktop build    -> out/<profile>/build/
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PS3R="$ROOT/tools/ps3recomp"
ELF="${1:-$ROOT/input/EBOOT.ELF}"
# UTF-8 mode: the lifter and the patchers read and write the lifted sources as UTF-8,
# not in the locale's encoding (cp1252 on Windows), so every platform gets the same bytes.
PY="${PY:-python3 -I} -X utf8"
JOBS="${JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-}}"

# The same explicit count bounds both lifters and the native compiler.
case "$JOBS" in
  "") ;;
  *[!0-9]*)
    echo "CMAKE_BUILD_PARALLEL_LEVEL must be a positive integer or empty." >&2
    exit 1 ;;
  *)
    if [[ ! "$JOBS" =~ [1-9] ]]; then
      echo "CMAKE_BUILD_PARALLEL_LEVEL must be a positive integer or empty." >&2
      exit 1
    fi ;;
esac

[ -f "$ELF" ] || { echo "No ELF at $ELF — put your decrypted EBOOT.ELF in input/"; exit 1; }
# The lift tools (rust/racit-lift): patch-lift checks the executable and patches the lift.
LIFT_TOOLS="${RACIT_LIFT_TARGET:-$ROOT/rust/racit-lift/target}"
command -v cargo >/dev/null || { echo "The build tools under rust/ need Rust: install it from https://rustup.rs (or Homebrew on macOS) and run this again."; exit 1; }
cargo build --release --quiet --manifest-path "$ROOT/rust/racit-lift/Cargo.toml" --target-dir "$LIFT_TOOLS"
# Repository rules (runtime patch line endings, no game data tracked): rust/racit-lift check-repo.
"$LIFT_TOOLS/release/check-repo" --root "$ROOT"
# .githooks/pre-push refuses pushes to main and deleting or moving release tags (AGENTS.md).
# A hooks path someone already set is left alone (CONTRIBUTING.md has the one-time setup).
if [ -d "$ROOT/.git" ] || [ -f "$ROOT/.git" ]; then
  if [ -z "$(git -C "$ROOT" config --get core.hooksPath)" ]; then
    git -C "$ROOT" config core.hooksPath .githooks \
      || echo "warning: couldn't turn on .githooks/pre-push. Run: git config core.hooksPath .githooks" >&2
  elif [ "$(git -C "$ROOT" config --get core.hooksPath)" != ".githooks" ]; then
    echo "note: core.hooksPath is $(git -C "$ROOT" config --get core.hooksPath), so .githooks/pre-push isn't active here." >&2
  fi
fi
PATCH_LIFT=("$LIFT_TOOLS/release/patch-lift" --root "$ROOT")
# lift-spu-jobs lifts the SPU job modules in parallel, each through ps3recomp's Python tools.
LIFT_SPU_JOBS=("$LIFT_TOOLS/release/lift-spu-jobs" --root "$ROOT" ${JOBS:+--jobs "$JOBS"})
export RACIT_PYTHON="${PY%% *}"
# Profiles identify both the disc region and the executable update.
"${PATCH_LIFT[@]}" --check-profile "$ELF" "${RACACIT_GAME_PROFILE:-auto}"
LIBSRE="${LIBSRE:-$ROOT/input/libsre.prx}"
[ -f "$LIBSRE" ] || { echo "No libsre.prx at $LIBSRE — decrypt dev_flash/sys/external/libsre.sprx with RPCS3"; exit 1; }
PROFILE="$("${PATCH_LIFT[@]}" --identify-profile "$ELF" "${RACACIT_GAME_PROFILE:-auto}")"
if [[ "$PROFILE" == *-1.00 ]]; then
  # A disc (the USA one, or the European copy scripts/retarget.py makes): the layout
  # windows/CMakeLists.txt and the releases build from.
  OUT="$ROOT/out"
  RECOMP="$ROOT/game/src/recomp"
  SPU="$ROOT/game/spu"
  PRX="$ROOT/game/prx"
  HOST="$ROOT/game"
  BUILD="${BUILD_DIR:-$ROOT/game/build}"
else
  # Any other version (update 1.20): a tree of its own, so it never overwrites the disc's.
  OUT="$ROOT/out/$PROFILE"
  RECOMP="$OUT/recomp"
  SPU="$OUT/spu"
  PRX="$OUT/prx"
  HOST="$OUT/host"
  BUILD="${BUILD_DIR:-$OUT/build}"
fi
export RACACIT_GAME_PROFILE="$PROFILE" RACACIT_OUT="$OUT" RACACIT_SPU_DIR="$SPU" RACACIT_PRX_DIR="$PRX"
export RACACIT_ELF="$ELF"
mkdir -p "$OUT" "$RECOMP" "$SPU" "$PRX" "$HOST"
# The disc builds game/main.cpp and game/stubs.cpp as they are; other versions get copies
# with their own function and data addresses.
[ "$HOST" = "$ROOT/game" ] || "$LIFT_TOOLS/release/prepare-game-host" --root "$ROOT" "$ELF" "$HOST" --profile "$PROFILE"

# The lift (stages 1 to 4) is skipped when nothing it reads changed and its published
# output is as the last lift left it (rust/racit-lift lift-stamp). RACIT_RELIFT=1 lifts anyway.
LIFT_STAMP=("$LIFT_TOOLS/release/lift-stamp")
STAMP="$OUT/.lift-stamp"
STAMP_ARGS=(--root "$ROOT" --elf "$ELF" --libsre "$LIBSRE" --profile "$PROFILE" "$RECOMP" "$SPU" "$PRX")
if "${LIFT_STAMP[@]}" check "$STAMP" "${STAMP_ARGS[@]}"; then
  echo "== 1-4/5 Lift unchanged since the last run: skipped (RACIT_RELIFT=1 lifts anyway)"
else
rm -f -- "$STAMP"

echo "== 1/5 Loader"
$PY "$PS3R/tools/ppu_loader.py" "$ELF" --output "$OUT"
BASE="$(basename "${ELF%.*}")"
export RACACIT_ELF_STEM="$BASE"
FUNCS="$OUT/$BASE.functions.json"
if ! $PY -c "import json,sys;d=json.load(open(sys.argv[1]));f=d.get('functions',d) if isinstance(d,dict) else d;sys.exit(0 if f else 1)" "$FUNCS"; then
  echo "   Loader found no OPD functions — falling back to heuristic find_functions.py"
  FUNCS="$OUT/$BASE.found_functions.json"
  $PY "$PS3R/tools/find_functions.py" "$ELF" --output "$FUNCS"
fi

echo "== 2/5 Ghidra names (optional)"
if [ "$PROFILE" = BCUS98124-1.00 ] && [ -f "$ROOT/analysis/ghidra/functions.json" ]; then
  $PY "$PS3R/tools/ghidra_names.py" "$ROOT/analysis/ghidra" -o "$OUT/ghidra_names.json" \
    || echo "   ghidra_names failed; continuing with func_ADDR names"
  $PY "$ROOT/scripts/name_pass.py" \
    || echo "   name_pass failed; continuing with string-derived names only"
else
  echo "   No analysis/ghidra/functions.json yet — skipping (run Ghidra on your PC, copy results in)"
fi

echo "== 3/5 PPU lift"
# names.json (name_pass.py) only adds comments above lifted functions.
LIFT_STAGE="$(mktemp -d "$OUT/.lift.XXXXXXXX")"
trap 'rm -rf -- "$LIFT_STAGE"' EXIT
PPU_STAGE="$LIFT_STAGE/recomp"
export RACACIT_SPU_DIR="$LIFT_STAGE/spu" RACACIT_PRX_DIR="$LIFT_STAGE/prx"
mkdir -p "$PPU_STAGE" "$RACACIT_SPU_DIR" "$RACACIT_PRX_DIR"
LIFT_ARGS=("$ELF" --functions "$FUNCS" --hle-stubs "$OUT/$BASE.imports.json" --output "$PPU_STAGE")
if [ -n "$JOBS" ]; then
  LIFT_ARGS+=(--jobs "$JOBS")
fi
if [ -f "$OUT/names.json" ]; then
  LIFT_ARGS+=(--names "$OUT/names.json")
fi
PS3RECOMP_CHUNK_LINES=${PS3RECOMP_CHUNK_LINES:-100000} $PY "$PS3R/tools/ppu_lifter.py" "${LIFT_ARGS[@]}"

"${PATCH_LIFT[@]}" "$PPU_STAGE" --elf "$ELF" --profile "$PROFILE"

echo "== 4/5 SPU images"
$PY "$PS3R/tools/extract_spu_images.py" "$ELF" --output "$OUT/spu_images" \
  || echo "   No embedded SPU images extracted"
# The SPU ELF images are lifted by lift_libsre.py (through build_spu_workloads:
# one symbol prefix and image id per image, game + libsre in one registry,
# game/spu/spu_workloads.c). Lifting them bare here gives every image the same
# spu_func_* names and the link fails on duplicates. Needs a decrypted
# libsre.prx from your own firmware in input/.
$PY "$ROOT/scripts/lift_libsre.py" "$LIBSRE"

# Raw SPURS policy modules and igPm job binaries (content-matched overlays),
# and the post-lift fixups (setjmp/longjmp, hoisted GCM read, Lua hooks).
"${LIFT_SPU_JOBS[@]}" "$ELF" --policy
"${LIFT_SPU_JOBS[@]}" "$ELF"
"${LIFT_SPU_JOBS[@]}" "$ELF" --extra
# The job modules of scripts/spu_submodules.txt (game/spu/spu_sub.c). Without
# this step a build kept whatever spu_sub.c was last generated by hand, and
# every module added to the list since ran in the SPU interpreter (v91: 109 of
# 144, the AsyncMoby animation and FXVis effect modules among them).
"${LIFT_SPU_JOBS[@]}" "$ELF" --sub
"${PATCH_LIFT[@]}" "$PPU_STAGE" --elf "$ELF" --profile "$PROFILE"

# Publish the patched sources without touching files CMake can reuse.
publish_lift() {
  local staged="$1" destination="$2" source target
  mkdir -p "$destination"
  for source in "$staged"/*; do
    [ -e "$source" ] || continue
    target="$destination/${source##*/}"
    if [ -d "$source" ]; then
      publish_lift "$source" "$target"
    elif ! cmp -s "$source" "$target"; then
      mv -f -- "$source" "$target"
    fi
  done
}

# Prune obsolete compiler inputs before moving files out of staging.
# Each published folder against its own staging folder (the disc's folders are not under $OUT).
prune_stale() {
  local published="$1" staged="$2" target; shift 2
  for target in "$@"; do
    [ -f "$target" ] || continue
    [ -f "$staged/${target#"$published/"}" ] || rm -- "$target"
  done
}
prune_stale "$RECOMP" "$PPU_STAGE" "$RECOMP"/ppu_recomp.c "$RECOMP"/ppu_recomp_*.c "$RECOMP"/ppu_recomp_*.cpp
prune_stale "$SPU" "$RACACIT_SPU_DIR" "$SPU"/*/spu_recomp.c
prune_stale "$PRX" "$RACACIT_PRX_DIR" "$PRX"/libsre/*.cpp
publish_lift "$PPU_STAGE" "$RECOMP"
publish_lift "$RACACIT_SPU_DIR" "$SPU"
publish_lift "$RACACIT_PRX_DIR" "$PRX"
export RACACIT_SPU_DIR="$SPU" RACACIT_PRX_DIR="$PRX"
"${LIFT_STAMP[@]}" write "$STAMP" "${STAMP_ARGS[@]}"
fi

# SKIP_DESKTOP=1: lift only (Windows: the build is windows/, see README).
[ "${SKIP_DESKTOP:-0}" = 1 ] && { echo "Lifted: $RECOMP and $SPU"; exit 0; }

echo "== 5/5 Desktop build"
CMAKE_ARGS=(-DPS3RECOMP_DIR="$PS3R" -DRECOMP_DIR="$RECOMP" -DSPU_DIR="$SPU"
            -DPRX_DIR="$PRX" -DHOST_DIR="$HOST" -DPS3RECOMP_RSX_VULKAN=ON
            -DRACACIT_GAME_PROFILE="$PROFILE" -DRACACIT_ELF="$ELF")
if [ -n "${PS3RECOMP_VULKAN_INCLUDE_DIR:-}" ]; then
  CMAKE_ARGS+=(-DPS3RECOMP_VULKAN_INCLUDE_DIR="$PS3RECOMP_VULKAN_INCLUDE_DIR")
elif [ -d "$ROOT/tools/Vulkan-Headers/include" ]; then
  CMAKE_ARGS+=(-DPS3RECOMP_VULKAN_INCLUDE_DIR="$ROOT/tools/Vulkan-Headers/include")
fi
if [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
  CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="$CMAKE_PREFIX_PATH")
elif [ -d "$ROOT/tools/sdl2" ]; then
  CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="$ROOT/tools/sdl2")
fi
cmake -S "$ROOT/game" -B "$BUILD" -G "${CMAKE_GENERATOR:-Ninja}" -DCMAKE_BUILD_TYPE=Release "${CMAKE_ARGS[@]}"
if [ -n "$JOBS" ]; then
  cmake --build "$BUILD" --parallel "$JOBS"
else
  cmake --build "$BUILD"
fi
echo "Done: $BUILD/RaCACiTRecomp"
