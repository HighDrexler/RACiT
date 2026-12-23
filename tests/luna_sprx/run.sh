#!/bin/bash
# LunaSDK mods in their PS3 form, tested without the game (luna_sprx_test.cpp).
#   tests/luna_sprx/run.sh <LunaSDK checkout> [output folder]
# zig's clang compiles the mods for the PS3's processor (big-endian PowerPC 64,
# ELFv1); link_prx.py makes the modules.
set -e
cd "$(dirname "$0")/../.."
L="$1"; O="${2:-out/luna_sprx_test}"; T=tests/luna_sprx
Z=tools/venv/Lib/site-packages/ziglang/zig.exe
PY="tools/venv/Scripts/python -I"
mkdir -p "$O"; rm -f "$O"/*.prx "$O"/*.o "$O"/*.exe
PPC="-target powerpc64-linux-gnu -mabi=elfv1 -mcpu=970 -g0 -fPIC -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables -fno-sanitize=all -ffp-contract=off"
CXX="-std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics"
$Z cc $PPC -O2 -fno-builtin -c $T/clib.c -o "$O/clib.o"
for opt in O0 O1 O2 O3 Os "O3 -mno-altivec" "O2 -mcpu=pwr4"; do
    n=$(echo "$opt" | tr -d ' =-')
    $Z cc $PPC -$opt -c $T/compute.c -o "$O/c_$n.o"
    $Z cc $PPC -$opt -Igame/luna -c $T/compute_mod.c -o "$O/m_$n.o"
    $PY $T/link_prx.py "$O/compute_$n.prx" "$O/m_$n.o" "$O/c_$n.o" "$O/clib.o"
done
objs=
for f in "$L"/sdk/src/*.cpp $T/sdk_mod.cpp; do
    o="$O/s_$(basename "$f" .cpp).o"
    $Z c++ $PPC $CXX -O2 -Wno-format -DLUNA_MOD_UNSAFE -I"$L/sdk/include" -I"$L/loader/core" -c "$f" -o "$o"
    objs="$objs $o"
done
core="$O/s_text.o"; $Z c++ $PPC $CXX -O2 -I"$L/loader/core" -c "$L/loader/core/text.cpp" -o "$core"
$PY $T/link_prx.py "$O/sdk_mod.prx" $objs "$core" "$O/clib.o"
cp "$L/tests/host/fixtures/hello.sprx" "$O/"
$Z cc -target x86_64-windows-gnu -O1 -ffp-contract=off -fno-sanitize=all -c $T/compute.c -o "$O/host_compute.o"
$Z c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Igame -Itools/ps3recomp/runtime/ppu \
    $T/luna_sprx_test.cpp game/luna_sprx.cpp game/luna_prx.cpp game/luna_ppu.cpp game/luna_compat.cpp "$O/host_compute.o" -o "$O/luna_sprx_test.exe"
"$O/luna_sprx_test.exe" "$O" $(sed -nE 's/.*\{ *"Hero_Get", *0x([0-9A-Fa-f]+)u?, *0x([0-9A-Fa-f]+)u?, *0x([0-9A-Fa-f]+)u? *\}.*/\1 \2 \3/p' game/luna_symbols.inc | head -1)
