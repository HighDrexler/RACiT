cmake_minimum_required(VERSION 3.20)
project(tod
    VERSION 0.0.1
    LANGUAGES C CXX
    DESCRIPTION "Ratchet & Clank: Tools of Destruction (PS3, BCUS98127 US disc, EBOOT 1.00) recompiled for Windows"
)
# Modelled on dod3-recomp/CMakeLists.txt and the SDK's templates/project/CMakeLists.txt.
# The game's code is NOT in this repository: tools/lift_ppu.ps1 and tools/lift_spu.ps1 generate it from
# the user's own elf/EBOOT.ELF into recompiled/ and spu/ (see README.md, "Building from source").

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# The two directories this project is built from
# ---------------------------------------------------------------------------
# PS3RECOMP_DIR: the toolkit checkout (submodule ps3recomp/ by default).
# RECOMP_DIR:    the lifter's output for this game (tools/lift_ppu.ps1 -> recompiled/).
if(NOT DEFINED PS3RECOMP_DIR)
    set(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ps3recomp")
endif()
get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)

set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recompiled" CACHE PATH
    "Directory holding the lifter's output: ppu_recomp.h and the lifted sources")
get_filename_component(RECOMP_DIR "${RECOMP_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")
message(STATUS "Lifted output:   ${RECOMP_DIR}")

if(NOT EXISTS "${PS3RECOMP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "No ps3recomp at ${PS3RECOMP_DIR}. Fetch the submodule "
        "(git submodule update --init) or pass -DPS3RECOMP_DIR=<checkout>.")
endif()
if(NOT EXISTS "${RECOMP_DIR}/ppu_recomp.h")
    message(FATAL_ERROR
        "No ppu_recomp.h in ${RECOMP_DIR}. Run tools/lift_ppu.ps1 first, "
        "or point -DRECOMP_DIR= at an existing lift.")
endif()

# The lifted translation units (globbed; re-run CMake after a fresh lift).
file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS
    "${RECOMP_DIR}/*.c"
    "${RECOMP_DIR}/*.cpp"
)
if(NOT RECOMP_SOURCES)
    message(FATAL_ERROR "${RECOMP_DIR} has a ppu_recomp.h but no .c/.cpp beside it.")
endif()
# q89: native synchronous collision slot (SPU_COLL_SYNC): PPU hook on func_004A34E0 (patched copy of ppu_recomp_002.cpp in build/gen/ppu)
option(TOD_COLL_SYNC "Synchronous collision slot: native execution in the PPU thread (SPU_COLL_SYNC=1/2 at run time, 0 = original)" ON)
# The native collision path runs generated tables (ps3recomp/runtime/spu/spu_coll_l2_gen_*.inc, spu_coll_l2_img.inc,
# spu_coll_sync_regs.inc): a mechanical translation of the game's SPU code, so NOT in this repository. Without them the
# option switches itself off and the game's own lifted collision SPU programs run (same result, slower).
# RACiT ToD 12/11: without them the engine runs the game's own lifted collision code on the calling thread
# (spu_coll_l2_lifted.inc); it needs only the two image binaries (spu/images, extracted from the game), embedded at configure time
# into build/gen/coll/spu_coll_l2_img.inc.
# Shelved 12/11 (native tickets stall in img 110 func_6468, see: opt in with -DTOD_COLL_LIFTED=ON.
option(TOD_COLL_LIFTED "Native collision on the lifted images (experimental, shelved)" OFF)
set(COLL_IMG_DIR "")
if(TOD_COLL_SYNC AND NOT TOD_COLL_LIFTED AND NOT EXISTS "${PS3RECOMP_DIR}/runtime/spu/spu_coll_l2_img.inc")
    message(STATUS "TOD_COLL_SYNC: native collision path OFF (generated tables absent; lifted engine shelved: -DTOD_COLL_LIFTED=ON)")
    set(TOD_COLL_SYNC OFF)
endif()
if(TOD_COLL_SYNC AND NOT EXISTS "${PS3RECOMP_DIR}/runtime/spu/spu_coll_l2_img.inc")
    set(_cbdir "${CMAKE_CURRENT_SOURCE_DIR}/spu/images")
    if(NOT EXISTS "${_cbdir}/igCollBroadSpu.bin" AND SPU_DIR AND EXISTS "${SPU_DIR}/images/igCollBroadSpu.bin")
        set(_cbdir "${SPU_DIR}/images")   # RACiT Android: the SPU tree is rac-tod's (SPU_DIR, cached or -D)
    endif()
    set(_cb110 "${_cbdir}/igCollBroadSpu.bin")
    set(_cb111 "${_cbdir}/igcollspu.bin")
    if(EXISTS "${_cb110}" AND EXISTS "${_cb111}")
        set(COLL_IMG_DIR "${CMAKE_BINARY_DIR}/gen/coll")
        set(_ci "/* generated at configure time from spu/images (game data: never commit) */\n")
        foreach(_p IN ITEMS "110;${_cb110}" "111;${_cb111}")
            list(GET _p 0 _id)
            list(GET _p 1 _f)
            file(READ "${_f}" _hex HEX)
            string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
            string(REGEX REPLACE "((0x..,){32})" "\\1\n" _hex "${_hex}")
            string(APPEND _ci "static const uint8_t k_l2_bin${_id}[] = {\n${_hex}\n};\n")
        endforeach()
        set(_co "")
        if(EXISTS "${COLL_IMG_DIR}/spu_coll_l2_img.inc")
            file(READ "${COLL_IMG_DIR}/spu_coll_l2_img.inc" _co)
        endif()
        if(NOT _co STREQUAL _ci)
            file(WRITE "${COLL_IMG_DIR}/spu_coll_l2_img.inc" "${_ci}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_cb110}" "${_cb111}")
        message(STATUS "TOD_COLL_SYNC: native collision on the lifted images (SPU_COLL_SYNC=1/2 at run time)")
    else()
        message(STATUS "TOD_COLL_SYNC: collision images not present: native collision path OFF")
        set(TOD_COLL_SYNC OFF)
    endif()
endif()
if(TOD_COLL_SYNC AND EXISTS "${RECOMP_DIR}/ppu_recomp_002.cpp")
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/coll_sync_ppu_patch.cmake")
    coll_sync_ppu_patch("${RECOMP_DIR}/ppu_recomp_002.cpp" "${CMAKE_BINARY_DIR}/gen/ppu/ppu_recomp_002.cpp" COLL_SYNC_PPU_002)
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${RECOMP_DIR}/ppu_recomp_002.cpp$" "${COLL_SYNC_PPU_002}")
endif()
# r121u: TOD_ASPECT Hor+ hook on the frustum builder (func_00597580) in ppu_recomp_002.cpp (on top of the coll_sync copy if any)
set(_P002 "")
foreach(_s IN LISTS RECOMP_SOURCES)
    if(_s MATCHES "ppu_recomp_002[.]cpp$")
        set(_P002 "${_s}")
    endif()
endforeach()
if(_P002)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/aspect_proj_ppu_patch.cmake")
    aspect_proj_ppu_patch("${_P002}" "${CMAKE_BINARY_DIR}/gen/ppu_aspect/ppu_recomp_002.cpp" ASPECT_PROJ_PPU_002)
    # 11/11: weapon descriptor lookup func_00463190 hooked (combat_log.cpp: TOD_WDESC_TRACE research)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/combat_log_ppu_patch.cmake")
    tod_lift_rename("${ASPECT_PROJ_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_desc/ppu_recomp_002.cpp" 00463190 DESC_PPU_002)
    # 11/11: the upgrade screen's start func_00488688 (combat_log.cpp: model animation of Mr. Zurkon, research)
    tod_lift_rename("${DESC_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_upg/ppu_recomp_002.cpp" 00488688 UPG_PPU_002)
    # 11/11: the model animation lookup func_004930C0 (the upgrade screen's model: Mr. Zurkon's robot has no (1, 0) animation)
    tod_lift_rename("${UPG_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_anim/ppu_recomp_002.cpp" 004930C0 ANIM_PPU_002)
    # 11/11: the entity allocator func_00523E58 (r4 = class index): spawn research (combat_log.cpp, TOD_SPAWN_TRACE)
    tod_lift_rename("${ANIM_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_spawn/ppu_recomp_002.cpp" 00523E58 SPAWN0_PPU_002)
    # 12/11: the config-based object builder func_00501270 (TOD_TYPE_TRACE: why a foreign type falls back to the base object)
    tod_lift_rename("${SPAWN0_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_ty3/ppu_recomp_002.cpp" 00501270 SPAWN1_PPU_002)
    tod_lift_rename("${SPAWN1_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_ty4/ppu_recomp_002.cpp" 0051E310 SPAWN2_PPU_002)
    tod_lift_rename("${SPAWN2_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_ty5/ppu_recomp_002.cpp" 0051E368 SPAWN3_PPU_002)
    tod_lift_rename("${SPAWN3_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_ty6/ppu_recomp_002.cpp" 0051E588 SPAWN4_PPU_002)
    # 12/11: effect id -> effect index for the effect engine func_005E5DD8 (TOD_FX_TRACE: the real caller of each effect)
    tod_lift_rename("${SPAWN4_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_fx2/ppu_recomp_002.cpp" 005E5DD8 SPAWN5_PPU_002)
    # 12/11: effect creation func_005D42C0 (r3 = effect id) and its only caller func_005F9C18 (virtual: its lr = game code)
    tod_lift_rename("${SPAWN5_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_fx3/ppu_recomp_002.cpp" 005D42C0 SPAWN6_PPU_002)
    tod_lift_rename("${SPAWN6_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_fx4/ppu_recomp_002.cpp" 005F9C18 SPAWN7_PPU_002)
    # 12/11: effect event dispatcher func_005F5F00 (foreign classes use their source level's effect conduit, fximport=)
    tod_lift_rename("${SPAWN7_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_fx5/ppu_recomp_002.cpp" 005F5F00 SPAWN_PPU_002)
    # RACiT photo mode: the render camera's matrices func_005996D8 (src/stubs/photo_cam.cpp: the free camera)
    tod_lift_rename("${SPAWN_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_photo/ppu_recomp_002.cpp" 005996D8 PHOTO_PPU_002)
    if(ANDROID)   # src/android/tod_cpus.cpp: the tick of the job library's wait loops
        tod_lift_rename("${PHOTO_PPU_002}" "${CMAKE_BINARY_DIR}/gen/ppu_wait/ppu_recomp_002.cpp" 005AC4F8 PHOTO_PPU_002)
    endif()
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${_P002}$" "${PHOTO_PPU_002}")
endif()
# 1.2.1: TOD_ARMOR_LOOK / TOD_REMOVE_HELMET hooks (armor getter func_001E2140, head read in func_001E4CF0) in ppu_recomp_000.cpp
set(_P000 "")
foreach(_s IN LISTS RECOMP_SOURCES)
    if(_s MATCHES "ppu_recomp_000[.]cpp$")
        set(_P000 "${_s}")
    endif()
endforeach()
if(_P000)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/armor_look_ppu_patch.cmake")
    armor_look_ppu_patch("${_P000}" "${CMAKE_BINARY_DIR}/gen/ppu_armor/ppu_recomp_000.cpp" ARMOR_LOOK_PPU_000)
    # 10/11: TOD_COMBAT_LOG hook on the damage delivery func_000BAE48 (same file, applied on the armor-patched copy)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/combat_log_ppu_patch.cmake")
    combat_log_ppu_patch("${ARMOR_LOOK_PPU_000}" "${CMAKE_BINARY_DIR}/gen/ppu_combat/ppu_recomp_000.cpp" COMBAT_LOG_PPU_000)
    # 15/11 research: hook on func_000BD0A8 (r3 = health component, r4 = hit record), TOD_COMBAT_LOG=3 logs "[hit]"
    tod_lift_rename("${COMBAT_LOG_PPU_000}" "${CMAKE_BINARY_DIR}/gen/ppu_hit/ppu_recomp_000.cpp" 000BD0A8 HIT_PPU_000)
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${_P000}$" "${HIT_PPU_000}")
endif()
# wide120: hook on the UI pixel transform (func_00660F58, patched copy of ppu_recomp_003.cpp in build/gen/ppu); TOD_ASPECT_UI at run time
if(EXISTS "${RECOMP_DIR}/ppu_recomp_003.cpp")
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/ui_xform_ppu_patch.cmake")
    ui_xform_ppu_patch("${RECOMP_DIR}/ppu_recomp_003.cpp" "${CMAKE_BINARY_DIR}/gen/ppu/ppu_recomp_003.cpp" UI_XFORM_PPU_003)
    # 11/11: moby manager's virtual "spawn class index" func_0068F328 (spawn research, combat_log.cpp TOD_SPAWN_TRACE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/combat_log_ppu_patch.cmake")
    tod_lift_rename("${UI_XFORM_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_spawn/ppu_recomp_003.cpp" 0068F328 SPAWN0_PPU_003)
    tod_lift_rename("${SPAWN0_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_spawn2/ppu_recomp_003.cpp" 0068EC88 SPAWN1_PPU_003)
    tod_lift_rename("${SPAWN1_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_spawn3/ppu_recomp_003.cpp" 0068EFC8 SPAWN2_PPU_003)
    # 12/11: ART id -> level class translate func_00651450 (TOD_ART_TRACE, dependency catalog for foreign enemies)
    tod_lift_rename("${SPAWN2_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_spawn4/ppu_recomp_003.cpp" 00651450 SPAWN3_PPU_003)
    # 12/11: effect id -> level effect index func_00613300 (TOD_FX_TRACE, effects of foreign enemies; found with rwatch=)
    tod_lift_rename("${SPAWN3_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_fx/ppu_recomp_003.cpp" 00613300 SPAWN4_PPU_003)
    # 12/11: update-object factory func_0068F5F0 and type config lookup func_00651368 (TOD_TYPE_TRACE)
    tod_lift_rename("${SPAWN4_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_ty1/ppu_recomp_003.cpp" 0068F5F0 SPAWN5_PPU_003)
    tod_lift_rename("${SPAWN5_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_ty2/ppu_recomp_003.cpp" 00651368 SPAWN6_PPU_003)
    # 12/11: spawn by ART id func_0068EEC8 (foreign code uses its source level's ids, combat_log.cpp)
    tod_lift_rename("${SPAWN6_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_ty8/ppu_recomp_003.cpp" 0068EEC8 SPAWN_PPU_003)
    # RACiT 12/11: SCREAM play-a-bank-sound func_006EC318 (src/stubs/ds_sound.cpp: the DualSense speaker)
    tod_lift_rename("${SPAWN_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_snd/ppu_recomp_003.cpp" 006EC318 SND_PPU_003)
    if(ANDROID)   # src/android/tod_cpus.cpp: the "done yet?" check of the same loops
        tod_lift_rename("${SND_PPU_003}" "${CMAKE_BINARY_DIR}/gen/ppu_wait/ppu_recomp_003.cpp" 007E5AA8 SND_PPU_003)
    endif()
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${RECOMP_DIR}/ppu_recomp_003.cpp$" "${SND_PPU_003}")
endif()
# 12/11: object pool allocation func_002525B8 (TOD_TYPE_TRACE, why a foreign type cannot be built)
if(EXISTS "${RECOMP_DIR}/ppu_recomp_011.cpp")
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/combat_log_ppu_patch.cmake")
    tod_lift_rename("${RECOMP_DIR}/ppu_recomp_011.cpp" "${CMAKE_BINARY_DIR}/gen/ppu_ty7/ppu_recomp_011.cpp" 002525B8 TY_PPU_011)
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${RECOMP_DIR}/ppu_recomp_011.cpp$" "${TY_PPU_011}")
endif()
# 16/11: dynamic difficulty multipliers func_002CDDD8 (diff_lock.cpp, TOD_DIFF_LOCK)
if(EXISTS "${RECOMP_DIR}/ppu_recomp_001.cpp")
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/combat_log_ppu_patch.cmake")
    tod_lift_rename("${RECOMP_DIR}/ppu_recomp_001.cpp" "${CMAKE_BINARY_DIR}/gen/ppu_diff/ppu_recomp_001.cpp" 002CDDD8 DIFF_PPU_001)
    # 17/11: the per-frame func_002CE620 too, so a menu change rebuilds the multipliers at once
    tod_lift_rename("${DIFF_PPU_001}" "${CMAKE_BINARY_DIR}/gen/ppu_diff2/ppu_recomp_001.cpp" 002CE620 DIFF_PPU_001B)
    # 17/11: the decrypter minigame step func_003B7CD8 (decrypt_fps.cpp, TOD_DECRYPT_FPS, issue #30)
    tod_lift_rename("${DIFF_PPU_001B}" "${CMAKE_BINARY_DIR}/gen/ppu_dec30/ppu_recomp_001.cpp" 003B7CD8 DIFF_PPU_001C)
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${RECOMP_DIR}/ppu_recomp_001.cpp$" "${DIFF_PPU_001C}")
endif()
# 09/11: the menus' UI vertex copies (func_0081A9A8 from func_00629400) wait for the renderer at a new pass (vendor flicker)
set(_P004 "")
foreach(_s IN LISTS RECOMP_SOURCES)
    if(_s MATCHES "ppu_recomp_004[.]cpp$")
        set(_P004 "${_s}")
    endif()
endforeach()
if(_P004)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tools/ui_copy_ppu_patch.cmake")
    ui_copy_ppu_patch("${_P004}" "${CMAKE_BINARY_DIR}/gen/ppu_uicopy/ppu_recomp_004.cpp" UI_COPY_PPU_004)
    list(TRANSFORM RECOMP_SOURCES REPLACE "^${_P004}$" "${UI_COPY_PPU_004}")
endif()
list(LENGTH RECOMP_SOURCES RECOMP_SOURCE_COUNT)
message(STATUS "Lifted sources:  ${RECOMP_SOURCE_COUNT} file(s)")

# ---------------------------------------------------------------------------
# ps3recomp runtime library (built from source, as dod3 does)
# ---------------------------------------------------------------------------
option(TOD_SYMBOLS "Debug info for the host code (Windows: /Z7 + /DEBUG)" ON)
if(WIN32 AND TOD_SYMBOLS)
    set(PS3RECOMP_DEBUG_INFO ON CACHE BOOL "Compile the runtime with debug info" FORCE)
endif()
# Controllers through SDL2 on Windows (the runtime's default there is XInput).
# SDL2 and zlib come from vcpkg (sdl2:x64-windows, zlib:x64-windows).
if(WIN32)
    set(PS3RECOMP_PAD_SDL2 ON CACHE BOOL "Windows: read controllers through SDL2 instead of XInput" FORCE)
endif()
set(PS3RECOMP_X86_LEVEL "x86-64-v3" CACHE STRING "-march for the ps3recomp runtime (main.cpp checks the CPU)")
# Keep the build machine's paths (and so the user name) out of the binary: __FILE__ becomes
# relative to the source tree. Must come before add_subdirectory so it covers the runtime too.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    if(MSVC)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/clang:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.>")
        # 2026-12-27: no on-demand guard at every access to another file's thread-local (the lifted PPU code had this already).
        # A program's own threads get their thread-locals set up when they start; the guard only matters in a DLL. It doubled
        # the thread-local lookups in the SPU code: 8 to 21 % of a job module's time.
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/Zc:tlsGuards->")
    else()
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.>")
    endif()
endif()
# ---- profile-guided build of the whole program (2026-12-27; as in A Crack in Time and Into the Nexus) ----
# PS3_PGO_GEN=ON: a training build. It counts how often each block runs and writes the counts every TOD_PGO_DUMP_S seconds
# to LLVM_PROFILE_FILE (src/main.cpp); llvm-profdata merge makes a .profdata of them. Slower, writes files: never shipped.
# PS3_PGO_PROFILE=<.profdata>: the profile a normal build is laid out by: function names, block hashes and counts only. A
# function whose code changed since is built without it. pgso off: code the training runs never reached is still built for
# speed. (TOD_PGO_* below is the older switch for two lifted files only: no gain.)
option(PS3_PGO_GEN "Training build: count the blocks that run" OFF)
set(PS3_PGO_PROFILE "" CACHE FILEPATH "Profile for the whole program (empty: none)")
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    if(MSVC)
        set(_pc "/clang:")
    else()
        set(_pc "")
    endif()
    if(PS3_PGO_GEN)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${_pc}-fprofile-generate>" "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-mllvm -disable-vp=true>")
    elseif(PS3_PGO_PROFILE)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${_pc}-fprofile-use=${PS3_PGO_PROFILE}>"
            "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-mllvm -pgso=false>" "$<$<COMPILE_LANGUAGE:C,CXX>:-Wno-profile-instr-unprofiled>"
            "$<$<COMPILE_LANGUAGE:C,CXX>:-Wno-profile-instr-out-of-date>" "$<$<COMPILE_LANGUAGE:C,CXX>:-Wno-backend-plugin>")
        # The profile is no file ninja knows of: its hash on the command line rebuilds what depends on it.
        file(MD5 "${PS3_PGO_PROFILE}" _prof_id)
        add_compile_definitions("$<$<COMPILE_LANGUAGE:C,CXX>:PS3_PGO_ID=${_prof_id}>")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS3_PGO_PROFILE}")
        message(STATUS "Profile:         ${PS3_PGO_PROFILE}")
    endif()
endif()
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk" EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# Python (the venv if present) and the HLE NID table
# ---------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/Scripts/python.exe")
    set(TOD_PYTHON "${CMAKE_CURRENT_SOURCE_DIR}/.venv/Scripts/python.exe")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python")
    set(TOD_PYTHON "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python")
else()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(TOD_PYTHON "${Python3_EXECUTABLE}")
endif()

# Maps every firmware import NID onto the runtime's handler (gen_hle_nids.py
# --all, the canonical invocation). The six imports the runtime lacks are
# registered by src/stubs/missing_hle.cpp instead (ps3_hle_register_ctx).
if(EXISTS "${RECOMP_DIR}/ppu_hle_nids.cpp")
    set(HLE_NID_TABLE "${RECOMP_DIR}/ppu_hle_nids.cpp")
    message(STATUS "HLE NID table:   ${HLE_NID_TABLE}")
else()
    set(HLE_NID_TABLE "${CMAKE_CURRENT_BINARY_DIR}/ppu_hle_nids.cpp")
    file(GLOB_RECURSE HLE_NID_SOURCES CONFIGURE_DEPENDS "${PS3RECOMP_DIR}/libs/*.c")
    set(HLE_NID_SOURCE_LIST "${CMAKE_CURRENT_BINARY_DIR}/hle_nid_sources.txt")
    file(GENERATE OUTPUT "${HLE_NID_SOURCE_LIST}" CONTENT "${HLE_NID_SOURCES}\n")
    add_custom_command(
        OUTPUT "${HLE_NID_TABLE}"
        COMMAND "${TOD_PYTHON}" "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                --out "${HLE_NID_TABLE}" --all
        DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                "${PS3RECOMP_DIR}/tools/nid_database.py"
                ${HLE_NID_SOURCES} "${HLE_NID_SOURCE_LIST}"
        COMMENT "Generating the HLE NID -> handler table")
    message(STATUS "HLE NID table:   generated (every module)")
endif()

# ---------------------------------------------------------------------------
# PPU boot scaffold (compiled here: each file includes the lift's ppu_recomp.h)
# ---------------------------------------------------------------------------
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

# ---------------------------------------------------------------------------
# Lifted SPU images (optional -- the build links without them). tools\lift_spu.ps1
# fills spu\: the Wws_Job policy module (spu\spurs_pm_wwsjob, image id 2), the WWS job
# modules (spu\jobmod_*, ids 200..) and the registries spu_workloads.c / jobmods_register.c.
# ---------------------------------------------------------------------------
set(SPU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/spu" CACHE PATH
    "Directory holding the lifted SPU images (<SPU_DIR>/<image>/spu_recomp.c)")
option(PORT_ENABLE_SPU "Compile and register the title's lifted SPU images" ON)
set(SPU_SOURCES "")
if(PORT_ENABLE_SPU)
    file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
    if(SPU_LIFTED)
        list(LENGTH SPU_LIFTED SPU_IMAGE_COUNT)
        message(STATUS "Lifted SPU:      ${SPU_IMAGE_COUNT} image(s)")
        # ring103: gancio nel prologo di igCollBroadSpu func_2640 (ticket ad anello della collisione, SPU_COLL_RING=1 a run time)
        set(COLL_RING_PATCHED "")
        if(TOD_COLL_SYNC)
            include("${CMAKE_CURRENT_SOURCE_DIR}/tools/coll_ring_patch.cmake")
            set(orig_igCollBroadSpu "${SPU_DIR}/igCollBroadSpu/spu_recomp.c")
            if(EXISTS "${orig_igCollBroadSpu}")
                coll_ring_patch("${orig_igCollBroadSpu}" "${CMAKE_BINARY_DIR}/gen/ring/igCollBroadSpu" COLL_RING_PATCHED)
                list(TRANSFORM SPU_LIFTED REPLACE "^${orig_igCollBroadSpu}$" "${COLL_RING_PATCHED}")
            endif()
        endif()
        # RACiT 12/11 (owner: "seriously address the frame dips"): upstream's release post-processes every lifted SPURS job
        # module with tools/rz109_apply.py (float loops / functions run with the host's round-toward-zero float ops, the same
        # bits; RZ109=0 at run time = the exact path, RZ109_SKIP=<module id> per module). Patched copies in build/gen/rz109;
        # the audio synth module (SPU_FAST_FP_TLS) is left alone.
        option(TOD_RZ109 "SPURS job modules: rz109 round-toward-zero float brackets (upstream release step)" ON)
        # RACiT Android 0.3.44: no brackets that switch the float mode twice a function; the thread stays in round-toward-zero and a
        # function only checks it (rz109_apply.py --sticky; the run loop in spu_channels.c restores the thread's mode).
        option(TOD_RZ109_STICKY "Android: rz109 keeps the thread in round-toward-zero between functions" ON)
        set(_rz_sticky "")
        if(ANDROID AND TOD_RZ109_STICKY)
            set(_rz_sticky --sticky)
        endif()
        set(RZ109_IMGS "")
        set(_rz_was "")
        if(EXISTS "${CMAKE_BINARY_DIR}/gen/rz109/options.txt")
            file(READ "${CMAKE_BINARY_DIR}/gen/rz109/options.txt" _rz_was)
        endif()
        if(ANDROID AND NOT _rz_was STREQUAL "sticky=${_rz_sticky}")   # another mode than last time: every copy again
            file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/gen/rz109")
            file(WRITE "${CMAKE_BINARY_DIR}/gen/rz109/options.txt" "sticky=${_rz_sticky}")
        endif()
        if(TOD_RZ109)
            # RACiT Android 0.3.40: one range check for a run of float ops, and brackets for loops with few float ops (rz109_apply.py)
            set(_rz_opt "")
            if(ANDROID)
                set(_rz_opt --batch --loops ${_rz_sticky})
            endif()
            set(_rz_n 0)
            foreach(_src IN LISTS SPU_LIFTED)
                get_filename_component(_dir "${_src}" DIRECTORY)
                get_filename_component(_img "${_dir}" NAME)
                if(NOT _img MATCHES "^jobmod_" OR _img MATCHES "d941e2fd8ed9")
                    continue()
                endif()
                set(_out "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.c")
                if(NOT EXISTS "${_out}" OR "${_src}" IS_NEWER_THAN "${_out}" OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" IS_NEWER_THAN "${_out}"
                   OR (ANDROID AND "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_mt_seed.py" IS_NEWER_THAN "${_out}"))
                    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/gen/rz109/${_img}")
                    execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" ${_rz_opt} "${_src}" "${_out}"
                                    RESULT_VARIABLE _rz_rc OUTPUT_QUIET ERROR_QUIET)
                    if(NOT _rz_rc EQUAL 0)
                        message(WARNING "rz109: ${_img} failed (${_rz_rc}); the exact path is used")
                        file(REMOVE "${_out}")
                        continue()
                    endif()
                    # RACiT Android 0.3.14: the 0.3.9 delay-loop rewrite (tools/spu_delay_elide.py, in place, idempotent) on
                    # every regenerated copy; it was applied by hand before, and a regeneration lost it
                    if(EXISTS "${_out}")
                        execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_delay_elide.py" "${_out}"
                                        RESULT_VARIABLE _de_rc OUTPUT_QUIET ERROR_QUIET)
                        if(NOT _de_rc EQUAL 0)
                            message(WARNING "spu_delay_elide: ${_img} failed (${_de_rc}); its delay loops keep their rounds")
                        endif()
                    endif()
                    # RACiT Android 0.3.44: the Mersenne Twister seeding loop as native code (tools/spu_mt_seed.py, in place, idempotent)
                    if(ANDROID AND EXISTS "${_out}")
                        execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_mt_seed.py" "${_out}"
                                        RESULT_VARIABLE _mt_rc OUTPUT_QUIET ERROR_QUIET)
                        if(NOT _mt_rc EQUAL 0)
                            message(WARNING "spu_mt_seed: ${_img} failed (${_mt_rc}); its seeding loop stays lifted")
                        endif()
                    endif()
                endif()
                if(NOT EXISTS "${_out}")   # nothing to bracket in this module: the original is used
                    continue()
                endif()
                configure_file("${_dir}/spu_recomp.h" "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.h" COPYONLY)
                list(TRANSFORM SPU_LIFTED REPLACE "^${_src}$" "${_out}")
                math(EXPR _rz_n "${_rz_n} + 1")
                list(APPEND RZ109_IMGS "${_img}")
            endforeach()
            message(STATUS "rz109:           ${_rz_n} job module(s) patched")
        endif()
        # RACiT Android 2026-12-20: register-promoted copies of the dynamic overlays (tools/spu_promote_copy.py ->
        # build/gen/promote/<img>). The job modules got their <fn>_p twins (SPU registers in C locals, chosen at run time by
        # spu_promote_enabled(), SPU_PROMOTE=0 = plain) in tools/lift_spu.ps1 step 5; the overlays were lifted later by
        # tools/lift_dynovl.py and never did, so they kept every register in ctx->gpr[], stored and reloaded around each
        # local-store access. The audio synth's overlay is ~37 % of the "spurs audio" thread; its mix loop (spu_func_00004980)
        # 2136 -> 842 arm64 instructions, 00005288 771 -> 269. SPU_PROMOTE_CHECK=<n> compares the twins at run time.
        option(TOD_SPU_PROMOTE_DYNOVL "Android: register-promoted twins for the dynamic SPU overlays" ON)
        if(ANDROID AND TOD_SPU_PROMOTE_DYNOVL)
            set(_pr_n 0)
            foreach(_src IN LISTS SPU_LIFTED)
                get_filename_component(_dir "${_src}" DIRECTORY)
                get_filename_component(_img "${_dir}" NAME)
                if(NOT _img MATCHES "^dynovl_")
                    continue()
                endif()
                set(_out "${CMAKE_BINARY_DIR}/gen/promote/${_img}/spu_recomp.c")
                if(NOT EXISTS "${_out}" OR "${_src}" IS_NEWER_THAN "${_out}"
                   OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_promote_copy.py" IS_NEWER_THAN "${_out}"
                   OR "${PS3RECOMP_DIR}/tools/promote_spu_c.py" IS_NEWER_THAN "${_out}"
                   OR "${PS3RECOMP_DIR}/tools/spu_lifter.py" IS_NEWER_THAN "${_out}")
                    execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_promote_copy.py"
                                            "${PS3RECOMP_DIR}/tools" "${_src}" "${_out}"
                                    RESULT_VARIABLE _pr_rc OUTPUT_QUIET ERROR_QUIET)
                    if(NOT _pr_rc EQUAL 0)
                        file(REMOVE "${_out}")
                    endif()
                endif()
                if(NOT EXISTS "${_out}")   # nothing to promote (or the tool failed): the original is built
                    continue()
                endif()
                configure_file("${_dir}/spu_recomp.h" "${CMAKE_BINARY_DIR}/gen/promote/${_img}/spu_recomp.h" COPYONLY)
                list(TRANSFORM SPU_LIFTED REPLACE "^${_src}$" "${_out}")
                math(EXPR _pr_n "${_pr_n} + 1")
            endforeach()
            message(STATUS "promote:         ${_pr_n} dynamic overlay(s) register-promoted")
        endif()
        # RACiT Android 0.3.40: rz109 on the run-time overlays as well (the job modules had it above). Their float ops all took the exact
        # path, one check an op: in Quest for Booty's fight the animation overlay 9B189C3B1D07A161 alone was 4.7 % of the job lanes. On
        # the register-promoted copies, so after that step. Not the audio synth 008A9B80635E2FAA (SPU_FAST_FP_ALWAYS). RZ109=0 /
        # RZ109_SKIP=<id> = off at run time, as for the job modules.
        option(TOD_RZ109_DYNOVL "Android: rz109 float brackets in the run-time overlays" ON)
        if(ANDROID AND TOD_RZ109 AND TOD_RZ109_DYNOVL)
            set(_rd_n 0)
            foreach(_src IN LISTS SPU_LIFTED)
                get_filename_component(_dir "${_src}" DIRECTORY)
                get_filename_component(_img "${_dir}" NAME)
                if(NOT _img MATCHES "^dynovl_" OR _img MATCHES "008A9B80635E2FAA")
                    continue()
                endif()
                set(_out "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.c")
                if(NOT EXISTS "${_out}" OR "${_src}" IS_NEWER_THAN "${_out}" OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" IS_NEWER_THAN "${_out}")
                    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/gen/rz109/${_img}")
                    execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" --batch --loops ${_rz_sticky} "${_src}" "${_out}"
                                    RESULT_VARIABLE _rz_rc OUTPUT_QUIET ERROR_QUIET)
                    if(NOT _rz_rc EQUAL 0)
                        message(WARNING "rz109: ${_img} failed (${_rz_rc}); the exact path is used")
                        file(REMOVE "${_out}")
                        continue()
                    endif()
                endif()
                if(NOT EXISTS "${_out}")   # nothing to bracket in this overlay
                    continue()
                endif()
                configure_file("${_dir}/spu_recomp.h" "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.h" COPYONLY)
                list(TRANSFORM SPU_LIFTED REPLACE "^${_src}$" "${_out}")
                math(EXPR _rd_n "${_rd_n} + 1")
                list(APPEND RZ109_IMGS "${_img}")
            endforeach()
            message(STATUS "rz109 overlays:  ${_rd_n} patched")
        endif()
        # RACiT Android 0.3.40: static hops between lifted functions as direct tail calls (tools/spu_tail_static.py -> build/gen/tail),
        # on whatever copy of the image the steps above chose. Not the two raw collision images. SPU_TAIL=0 = off at run time.
        option(TOD_SPU_TAIL_STATIC "Android: static SPU hops as guarded tail calls" ON)
        if(ANDROID AND TOD_SPU_TAIL_STATIC)
            set(_tl_n 0)
            foreach(_src IN LISTS SPU_LIFTED)
                get_filename_component(_dir "${_src}" DIRECTORY)
                get_filename_component(_img "${_dir}" NAME)
                if(NOT _img MATCHES "^(jobmod_|dynovl_|spurs_pm_wwsjob$)")
                    continue()
                endif()
                set(_out "${CMAKE_BINARY_DIR}/gen/tail/${_img}/spu_recomp.c")
                if(NOT EXISTS "${_out}" OR "${_src}" IS_NEWER_THAN "${_out}"
                   OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_tail_static.py" IS_NEWER_THAN "${_out}")
                    execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_tail_static.py" "${_src}" "${_out}"
                                    RESULT_VARIABLE _tl_rc OUTPUT_QUIET ERROR_QUIET)
                    if(NOT _tl_rc EQUAL 0)
                        file(REMOVE "${_out}")
                    endif()
                endif()
                if(NOT EXISTS "${_out}")   # no static hop (or the tool failed): the image as it was
                    continue()
                endif()
                configure_file("${_dir}/spu_recomp.h" "${CMAKE_BINARY_DIR}/gen/tail/${_img}/spu_recomp.h" COPYONLY)
                list(TRANSFORM SPU_LIFTED REPLACE "^${_src}$" "${_out}")
                math(EXPR _tl_n "${_tl_n} + 1")
            endforeach()
            # 2026-12-28: the sound mixer's four hot loops in NEON (racacit_native_mix.h, from A Crack in Time), in front of the lifted ones
            set(_mixc "${CMAKE_BINARY_DIR}/gen/tail/dynovl_008A9B80635E2FAA/spu_recomp.c")
            if(EXISTS "${_mixc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/spu_mix_hook.py" "${_mixc}" RESULT_VARIABLE _mx_rc OUTPUT_QUIET ERROR_QUIET)
                message(STATUS "sound mixer:     NEON loops, result ${_mx_rc}")
            endif()
            # 2026-12-28: the animation job's four small loops as plain halfword code (Windows has three of them since 2026-12-21)
            set(_animc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_00b730f78d78_e2F88_at00A10200/spu_recomp.c")
            if(EXISTS "${_animc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/anim_fast_apply.py" "${_animc}" RESULT_VARIABLE _an_rc OUTPUT_VARIABLE _an_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _an_out "${_an_out}")
                message(STATUS "animation job:   native loops, result ${_an_rc} (${_an_out})")
            endif()
            # 2026-12-28: the bone loop the main thread waits for most (4.3 times as fast on the Thor)
            set(_bonec "${CMAKE_BINARY_DIR}/gen/tail/jobmod_7a2e3b70792b_e31F0_at00A2F580/spu_recomp.c")
            if(EXISTS "${_bonec}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/bone_fast_apply.py" "${_bonec}" RESULT_VARIABLE _bo_rc OUTPUT_VARIABLE _bo_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _bo_out "${_bo_out}")
                message(STATUS "bone job:        native loop, result ${_bo_rc} (${_bo_out})")
            endif()
            # 2026-12-29: the triangle job's vertex and winding loops (the lifted ones never took their batched path: a marker in the fourth word)
            set(_trimc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_d6470883a345_e1CD8_at00A36180/spu_recomp.c")
            if(EXISTS "${_trimc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/trim_fast_apply.py" "${_trimc}" RESULT_VARIABLE _tr_rc OUTPUT_VARIABLE _tr_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _tr_out "${_tr_out}")
                message(STATUS "triangle job:    native loops, result ${_tr_rc} (${_tr_out})")
            endif()
            # 2026-12-29: the animation job's matrix loop, a bone a pass, without the call and its ~160 register moves
            set(_matc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_00b730f78d78_e2F88_at00A10200/spu_recomp.c")
            if(EXISTS "${_matc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/mat_fast_apply.py" "${_matc}" RESULT_VARIABLE _ma_rc OUTPUT_VARIABLE _ma_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _ma_out "${_ma_out}")
                message(STATUS "matrix job:      native loop, result ${_ma_rc} (${_ma_out})")
            endif()
            message(STATUS "static tails:    ${_tl_n} image(s)")
        endif()
        # spu_dispatch_mt.c: the musttail indirect-branch path, excluded from the
        # runtime library on purpose; it must be built here, by clang.
        list(APPEND SPU_SOURCES ${SPU_LIFTED} "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
        if(TOD_COLL_SYNC)
            list(APPEND SPU_SOURCES "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c")
        endif()
        foreach(gen IN ITEMS spu_workloads.c jobmods_register.c spu_raw_workloads.c taskset_policy_bytes.c dynovl_register.c)
            if(EXISTS "${SPU_DIR}/${gen}")
                list(APPEND SPU_SOURCES "${SPU_DIR}/${gen}")
            else()
                message(STATUS "  (no ${gen} -- not registered)")
            endif()
        endforeach()
    else()
        message(STATUS "Lifted SPU:      none found in ${SPU_DIR}")
    endif()
endif()

# ---------------------------------------------------------------------------
# The executable
# ---------------------------------------------------------------------------
# Dear ImGui (third_party/imgui, v1.92.9b, MIT) for the settings overlay.
set(TOD_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
set(TOD_IMGUI_SOURCES
    "${TOD_IMGUI_DIR}/imgui.cpp" "${TOD_IMGUI_DIR}/imgui_draw.cpp"
    "${TOD_IMGUI_DIR}/imgui_tables.cpp" "${TOD_IMGUI_DIR}/imgui_widgets.cpp"
    "${TOD_IMGUI_DIR}/backends/imgui_impl_dx12.cpp")
set(PORT_SOURCES
    src/main.cpp
    src/stubs/missing_hle.cpp
    src/stubs/lua_eh.cpp
    src/stubs/ui_xform.cpp           # wide120: func_00660F58 (HUD pixel transform) for TOD_ASPECT_UI
    src/stubs/aspect_hor.cpp         # r121u: TOD_ASPECT Hor+ (render camera FOV)
    src/stubs/combat_log.cpp         # 10/11: TOD_COMBAT_LOG (damage sent/applied, XP per weapon)
    src/stubs/ds_sound.cpp           # RACiT 12/11: func_006EC318 (SCREAM sound start) for the DualSense speaker
    src/stubs/tod_zurkon.cpp         # 11/11: TOD_ZURKON_WEAPON (Mr. Zurkon as a weapon)
    src/stubs/armor_look.cpp         # 1.2.1: TOD_ARMOR_LOOK, TOD_REMOVE_HELMET (Ratchet's look with armor)
    src/stubs/diff_lock.cpp          # 16/11: TOD_DIFF_LOCK, TOD_DIFFICULTY (dynamic difficulty held at the chosen level)
    src/stubs/decrypt_fps.cpp        # 17/11: TOD_DECRYPT_FPS (decrypter minigame at 60 fps, issue #30)
    src/stubs/ui_sync.cpp            # 09/11: menus wait for the renderer before rewriting UI vertices (vendor flicker)
    src/stubs/photo_cam.cpp          # RACiT photo mode: free camera (func_005996D8), clock, Ratchet (RACACIT_PHOTO_MODE)
    src/kernel/edgezlib_native.cpp
    src/input/host_input.cpp
    src/input/key_bindings.cpp       # keyboard / mouse bindings (KEY_* in tod.ini, F1 page Controls tab)
    src/input/tod_bot.cpp           # TOD_BOT waypoint bot for benchmarks
    src/input/tod_autopilot.cpp     # TOD_AUTOPILOT: Ratchet plays by himself (tests)
    src/input/tod_cheat.cpp         # TOD_CHEAT cheat menu (god, heal, bolts, ammo, status)
    src/input/tod_rwatch.cpp        # research 12/11: rwatch= read watch on a guest page (who reads a table)
    src/input/tod_dualsense.cpp     # DualSense adaptive triggers per weapon (+ speaker)
    src/patches/prompts.cpp          # button prompts in the pad's own glyphs
    src/patches/sixaxis_default.cpp  # SIXAXIS off by default (TOD_SIXAXIS)
    src/patches/level_streams.cpp
    src/patches/menu_archive.cpp     # patched Options archive built at start (TOD_MENU)
    src/patches/mods.cpp             # mods\ folder: files read instead of the game's (TOD_MODS)
    src/ui/tod_overlay.cpp           # F1 / SELECT held settings page (Dear ImGui over the D3D12 present)
    src/ui/tod_photo.cpp             # RACiT photo mode: panel, input, free camera, PNG (the launcher's Photo mode mod)
    src/ui/tod_logo.cpp              # RACiT launcher art: the title logo cut out of the boot movie, once
    src/ui/tod_logv2_host.cpp        # logv2: host fields of the structured log (CPU/GPU/RAM, threads, position, F7 mark)
    ${TOD_IMGUI_SOURCES}
    src/ui/tod_settings_menu.cpp     # ANTIALIASING row of the game's Options page (host natives)
    src/discord/discord_rpc.cpp     # Discord Rich Presence (own thread, named-pipe IPC, no SDK)
    src/discord/discord_level.cpp   # what the status says: current level / state from guest memory
    src/settings.cpp                # tod.ini
    src/update/update_check.cpp     # 1.1: release version + background check for a newer release (TOD_UPDATE_CHECK)
    src/install/crypto.cpp          # first-run installer (tod --install)
    src/install/self.cpp
    src/install/iso.cpp
    src/install/install.cpp
)
if(TOD_COLL_SYNC)
    list(APPEND PORT_SOURCES src/stubs/coll_sync.cpp)   # q89: SPU_COLL_SYNC, func_004A34E0 (synchronous collision slot)
    if(ANDROID)   # 2026-12-21 (from Quest for Booty 0.3.40): the main thread helps with the ring while it waits for its own ticket
        set_property(SOURCE src/stubs/coll_sync.cpp APPEND PROPERTY COMPILE_DEFINITIONS
                     COLL_RING_WAIT=func_004A2B78 COLL_RING_WAIT_LIFTED=func_004A2B78_lifted)
    endif()
endif()
if(ANDROID)
    # RACiT Android (android/CMakeLists.txt): the Windows-only host parts stay out -- the Dear ImGui settings page over
    # the D3D12 present, photo mode's and the logo grab's D3D12 passes, the Discord pipe, the update check and the
    # unused installer. src/android/ stands in for what the rest of the port calls in them (the launcher has the
    # settings; yes / no boxes and the save-slot picker are Android dialogs).
    list(REMOVE_ITEM PORT_SOURCES ${TOD_IMGUI_SOURCES}
         src/ui/tod_overlay.cpp src/ui/tod_photo.cpp
         src/discord/discord_rpc.cpp src/update/update_check.cpp
         src/install/crypto.cpp src/install/self.cpp src/install/iso.cpp src/install/install.cpp)
    list(APPEND PORT_SOURCES
         src/android/tod_android.cpp       # files folder, log to logcat / log.txt, settings, JNI
         src/android/tod_cpus.cpp          # which core each thread runs on; the main thread's waits for SPU jobs
         src/android/tod_android_ui.cpp    # what tod_overlay.cpp & co. provide on Windows
         src/android/tod_win_extra.cpp     # GetAsyncKeyState over SDL (tod_win_extra.h)
         src/android/tod_companion.cpp     # the dual-screen companion's NativeBridge (RACiT app)
         src/android/tod_touch.cpp)        # on-screen touch controls into port 0 (src/acitr touch_controls.c)
endif()

# Exe icon: res/tod.ico (the project's own artwork); a local/tod.ico (gitignored, never committed) overrides it.
set(TOD_ICON_RC "")
set(TOD_ICON "${CMAKE_SOURCE_DIR}/res/tod.ico")
if(EXISTS "${CMAKE_SOURCE_DIR}/local/tod.ico")
    set(TOD_ICON "${CMAKE_SOURCE_DIR}/local/tod.ico")
endif()
if(WIN32 AND EXISTS "${TOD_ICON}")
    enable_language(RC)
    file(WRITE "${CMAKE_BINARY_DIR}/gen/tod_icon.rc"
         "101 ICON \"${TOD_ICON}\"
")
    set(TOD_ICON_RC "${CMAKE_BINARY_DIR}/gen/tod_icon.rc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TOD_ICON}")
endif()
if(ANDROID)
    # libtod.so: SDLActivity (TodActivity in the RACiT app) loads it and calls SDL_main.
    add_library(${PROJECT_NAME} SHARED
        ${PORT_SOURCES}
        ${PS3RECOMP_SCAFFOLD}
        ${HLE_NID_TABLE}
        ${RECOMP_SOURCES}
        ${SPU_SOURCES}
    )
else()
add_executable(${PROJECT_NAME}
    ${PORT_SOURCES}
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${RECOMP_SOURCES}
    ${SPU_SOURCES}
    ${TOD_ICON_RC}
)
endif()

# The lifted SPU code: same x86-64 level as the PPU code (main.cpp checks the CPU);
# TOD_SPU_X86_LEVEL=x86-64-v2 for the old SSE4.1 build.
set(TOD_SPU_X86_LEVEL "x86-64-v3" CACHE STRING "-march for the lifted SPU code on x86-64")
if(SPU_SOURCES)
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
    # RACiT Android 2026-12-18: the lifted code reaches g_spu_trampoline_fn through a per-context pointer instead of
    # the dlopen'ed library's TLS resolver (spu_context.h SPU_TF_CTX; arm64 clang only, ignored elsewhere).
    option(TOD_SPU_TF_CTX "Lifted SPU code: trampoline slot through the context, not a TLS resolver call" ON)
    if(TOD_SPU_TF_CTX AND ANDROID)
        set(_tf_src ${SPU_SOURCES})
        list(FILTER _tf_src EXCLUDE REGEX "spu_coll_sync[.]c$")   # the native collision driver must touch the real thread-local
        set_property(SOURCE ${_tf_src} APPEND PROPERTY COMPILE_DEFINITIONS SPU_TF_CTX)
    endif()
    # RACiT Android 2026-12-20 (spu_context.h, from ACiT's runtime): the lifted images without local-store diagnostics on
    # the hot path (SPU_LS_DIAG=0: no possible out-of-line call per access, so SPU registers stay in host registers across
    # it) and with the separate-storage hint (SPU_LS_SEPARATE: a local-store store does not touch the context). Only the
    # spu_recomp.c images: never spu_coll_sync.c (it sets up its own context's ls) or the registration files.
    option(TOD_SPU_LS_FAST "Android: lifted SPU images without local-store diagnostics, with the separate-storage hint" ON)
    if(TOD_SPU_LS_FAST AND ANDROID)
        set(_ls_src ${SPU_SOURCES})
        list(FILTER _ls_src INCLUDE REGEX "/spu_recomp[.]c$")
        set_property(SOURCE ${_ls_src} APPEND PROPERTY COMPILE_DEFINITIONS SPU_LS_DIAG=0 SPU_LS_SEPARATE=1)
    endif()
    option(TOD_SPU_AUDIO_FASTFP "Android: synth images always use the host float ops (no thread-local flag per op)" ON)
    # The audio synth's DSP images (NextSynth: the streamed overlay and its jobmod
    # twin) may run host float ops on the synth's own thread (spu_helpers.h).
    foreach(img IN ITEMS dynovl_008A9B80635E2FAA jobmod_d941e2fd8ed9_e0080_at0099B080)
        set(_isrc "${SPU_DIR}/${img}/spu_recomp.c")
        set(_ipro "${CMAKE_BINARY_DIR}/gen/promote/${img}/spu_recomp.c")   # its promoted copy, when the build uses one
        set(_itl "${CMAKE_BINARY_DIR}/gen/tail/${img}/spu_recomp.c")       # its copy with static tail calls
        if(_itl IN_LIST SPU_SOURCES)
            set(_isrc "${_itl}")
        elseif(_ipro IN_LIST SPU_SOURCES)
            set(_isrc "${_ipro}")
        endif()
        if(EXISTS "${_isrc}")
            set_property(SOURCE "${_isrc}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_FAST_FP_TLS)
            if(ANDROID AND TOD_SPU_AUDIO_FASTFP)   # no per-op thread-local flag (spu_helpers.h SPU_FAST_FP_ALWAYS)
                set_property(SOURCE "${_isrc}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_FAST_FP_ALWAYS)
                if(NOT DEFINED TOD_SPU_AUDIO_FZ OR TOD_SPU_AUDIO_FZ)   # 2026-12-28: denormals are the processor's business (FPCR.FZ on the synth's thread)
                    set_property(SOURCE "${_isrc}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_FAST_FP_FZ)
                endif()
            endif()
        endif()
    endforeach()
    # The two raw collision SPU images (110 igCollBroadSpu, 111 igcollspu): their fa/fs/fm/fma/fms/fnms are the host's
    # float ops while their thread runs with MXCSR = RZ|DAZ|FTZ (spu_helpers.h SPU_RZ_FP_TLS; SPU_RZ_FP=0 turns it off).
    option(TOD_SPU_RZ_FP "Collision SPU images: host float ops in round-toward-zero mode instead of the exact FP path" ON)
    # Android: without the thread-local g_spu_rz test per op (spu_helpers.h SPU_RZ_FP_ALWAYS; a TLS resolver call each in the
    # dlopen'ed libtod.so). Only for the collision images and the native collision driver, never wid102 (RZ inside its loop only).
    option(TOD_SPU_RZ_ALWAYS "Android: collision images always take the RZ host float ops (no thread-local flag per op)" ON)
    set(_rz_defs SPU_RZ_FP_TLS)
    if(ANDROID AND TOD_SPU_RZ_ALWAYS)
        list(APPEND _rz_defs SPU_RZ_FP_ALWAYS)
    endif()
    if(TOD_SPU_RZ_FP)
        foreach(img IN ITEMS igCollBroadSpu igcollspu)
            if(EXISTS "${SPU_DIR}/${img}/spu_recomp.c")
                set_property(SOURCE "${SPU_DIR}/${img}/spu_recomp.c" APPEND PROPERTY COMPILE_DEFINITIONS ${_rz_defs})
            endif()
        endforeach()
        if(COLL_RING_PATCHED)
            set_property(SOURCE "${COLL_RING_PATCHED}" APPEND PROPERTY COMPILE_DEFINITIONS ${_rz_defs})
        endif()
    endif()
    # wid102: SharedJobList1 job module 9f077839ea6c (4x4 matrix multiply loop at LS 0x4600): float ops as host RZ ops
    # inside the loop only. The module copy in SPU_DIR must be patched by tools/wid102_rz_apply.py (WID102_ENTER);
    # WID102_RZ=0 at run time restores the exact path.
    option(TOD_WID1_RZ "wid1 matrix job: host float ops in round-toward-zero mode inside its loop" ON)
    if(TOD_WID1_RZ)
        set(_w102 "${SPU_DIR}/jobmod_9f077839ea6c_e09B0_at00A3DB00/spu_recomp.c")
        if(EXISTS "${_w102}")
            file(STRINGS "${_w102}" _w102_hit REGEX "WID102_ENTER" LIMIT_COUNT 1)
            if(_w102_hit)
                set_property(SOURCE "${_w102}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_RZ_FP_TLS)
            endif()
        endif()
    endif()
    if(TOD_COLL_SYNC)
        set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY COMPILE_DEFINITIONS ${_rz_defs})
        if(ANDROID)
            # 2026-12-21, from Quest for Booty 0.3.39 / 0.3.40 (+14 % fps there): ring tickets run whole on the raw 110 thread, on its own LS
            # (SPU_COLL_RING=3, SPU_COLL_INLINE_DIRECT=1; the ring bases are igCollBroadSpu LS 0x2ACB0 / 0x2ACC0 as in QfB, read after
            # tod.ini), and the main thread's private LS is kept until a special ticket changes the object tables. tod.ini: SPU_COLL_RING=0,
            # SPU_COLL_SYNC_STATE=0, QFB_RING_HELP=0 = as before.
            set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY COMPILE_DEFINITIONS
                         COLL_RING_LS_A=0x2ACB0u COLL_RING_LS_B=0x2ACC0u COLL_RING_LAZY=1 COLL_RING_ANDROID_DEFAULT=3
                         COLL_RING_DIRECT_DEFAULT=1 COLL_STATE_GEN=1)
        endif()
        if(COLL_IMG_DIR)
            set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${COLL_IMG_DIR}")
        endif()
    endif()
    # -frounding-math: the code runs truncating (spu_helpers.h); without it the compiler works out constant expressions in
    # round to nearest and drops "times 1.0", one bit off or an uncleared word in a few places.
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
            set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2;-march=${TOD_SPU_X86_LEVEL};/clang:-fno-math-errno;/clang:-frounding-math")
        else()
            set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
        endif()
    endif()
    # RACiT Android 0.3.44: the images rz109 touched run float ops in round-toward-zero mode: the compiler must not compute or rewrite
    # any of them for the nearest mode (x * -1.0f became a sign flip, which leaves a denormal in its lane).
    if(ANDROID AND RZ109_IMGS)
        set(_rm_n 0)
        foreach(_src IN LISTS SPU_SOURCES)
            get_filename_component(_dir "${_src}" DIRECTORY)
            get_filename_component(_img "${_dir}" NAME)
            if(_img IN_LIST RZ109_IMGS)
                set_property(SOURCE "${_src}" APPEND PROPERTY COMPILE_OPTIONS "-frounding-math")
                math(EXPR _rm_n "${_rm_n} + 1")
            endif()
        endforeach()
        message(STATUS "rounding math:   ${_rm_n} image(s)")
    endif()
    # Android 0.3.29: native collision is on by default (SPU_COLL_SYNC), but the PGO profile (tod_0327) was taken with it off, so
    # every count in its engine is zero and the profile would treat the hot path as never run: built without the profile.
    if(ANDROID AND TOD_COLL_SYNC AND TOD_ANDROID_PGO MATCHES "tod_0327")
        set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY COMPILE_OPTIONS "-fno-profile-instr-use")
    endif()
    # Debug info for the synth images only (TOD_SYMBOLS): the sampler's RVAs then
    # resolve to their lifted functions with llvm-symbolizer (PS3_SAMPLE_SPU).
    if(MSVC AND TOD_SYMBOLS)
        foreach(img IN ITEMS dynovl_008A9B80635E2FAA jobmod_d941e2fd8ed9_e0080_at0099B080)
            if(EXISTS "${SPU_DIR}/${img}/spu_recomp.c")
                set_property(SOURCE "${SPU_DIR}/${img}/spu_recomp.c" APPEND PROPERTY COMPILE_OPTIONS "/Z7")
            endif()
        endforeach()
    endif()
endif()

if(WIN32 AND TOD_SYMBOLS)
    set_source_files_properties(${PORT_SOURCES} ${PS3RECOMP_SCAFFOLD} ${HLE_NID_TABLE}
        PROPERTIES COMPILE_OPTIONS "/Z7")
    if(SPU_SOURCES)
        set_property(SOURCE ${SPU_SOURCES} APPEND PROPERTY COMPILE_OPTIONS "/Z7")
    endif()
    # /PDBALTPATH: the exe records "tod.pdb", not the absolute path of the build directory.
    target_link_options(${PROJECT_NAME} PRIVATE /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:tod.pdb)
endif()

# lua_eh.cpp throws C++ exceptions through lifted code (Lua longjmp). /EHs, not
# /EHsc: with /EHsc extern "C" callees (ps3_indirect_call) are assumed not to
# throw and the catch can be optimised away. (Appended after the /Z7 block,
# which replaces COMPILE_OPTIONS.)
if(MSVC)
    set_property(SOURCE src/ui/tod_overlay.cpp APPEND PROPERTY COMPILE_OPTIONS /utf-8)   # UTF-8 source
    set_property(SOURCE src/ui/tod_settings_menu.cpp APPEND PROPERTY COMPILE_OPTIONS /utf-8)   # UTF-8 source (tod_menu_text.inc)
endif()
if(MSVC)
    set_property(SOURCE src/stubs/lua_eh.cpp APPEND PROPERTY COMPILE_OPTIONS /EHs /EHc-)  # /EHsc is in CMAKE_CXX_FLAGS: /EHs alone keeps c
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    "${RECOMP_DIR}"                            # the generated ppu_recomp.h
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"        # win32_compat.h
    "${PS3RECOMP_DIR}/libs/video"
    "${PS3RECOMP_DIR}/libs/input"              # cellPad.h (src/input/host_input.cpp)
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_BINARY_DIR}/gen"                  # prompts_data.h
    "${CMAKE_CURRENT_SOURCE_DIR}/src"           # settings.h, install/*.h
    "${TOD_IMGUI_DIR}"                          # imgui.h, backends/imgui_impl_dx12.h
)
target_link_libraries(${PROJECT_NAME} PRIVATE ps3recomp_runtime)
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

if(ANDROID)
    target_link_libraries(${PROJECT_NAME} PRIVATE SDL2::SDL2 log android)
    # The port's host code was written against <windows.h>: src/android/winshim/windows.h and the force-included
    # tod_win_extra.h give it the runtime's compat layer plus the few calls it adds (keys over SDL, no desktop).
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/android/winshim)
    set_property(SOURCE ${PORT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS "-include${CMAKE_CURRENT_SOURCE_DIR}/src/android/tod_win_extra.h")
    # Line tables for the host code (crash and profile reports); stripped in the APK, the .debug copy stays outside.
    set_property(SOURCE ${PORT_SOURCES} ${PS3RECOMP_SCAFFOLD} APPEND PROPERTY COMPILE_OPTIONS -gline-tables-only)

    # A Crack in Time's Android renderer in place of the runtime's draw engine and Vulkan engine (2026-12-13,
    #. src/acitr/ holds its files as A Crack in Time's Android tree has them
    # (src/acitr/SOURCE.txt), every global name acitr_-prefixed by the force-included acitr_names.h, so they link
    # beside the runtime's own renderer; a library of their own, with only their own headers. The runtime's entry
    # points hand over to it (ps3recomp/libs/video/rsx_acitr_route.h) when it is on: RSX_RENDERER=tod at run
    # time keeps the runtime's renderer.
    option(TOD_ACITR "Android: A Crack in Time's renderer (src/acitr; RSX_RENDERER=acit|tod at run time)" ON)
    if(TOD_ACITR)
        set(_acitr "${CMAKE_CURRENT_SOURCE_DIR}/src/acitr")
        add_library(tod_acitr STATIC
            ${_acitr}/acitr_bridge.c
            ${_acitr}/acitr_engine.c                     # libs/video/rsx_draw_engine.c + seed_state
            ${_acitr}/libs/video/rsx_be_proxy.c
            ${_acitr}/libs/video/rsx_commands.c
            ${_acitr}/libs/video/rsx_dispatch.c
            ${_acitr}/libs/video/rsx_fp_decompiler.c
            ${_acitr}/libs/video/rsx_vp_decompiler.c
            ${_acitr}/libs/video/rsx_texture_layout.c
            ${_acitr}/libs/video/rsx_tiling.c
            ${_acitr}/libs/video/rsx_vertex_compact.c
            ${_acitr}/libs/video/rsx_vertex_fetch.c
            ${_acitr}/libs/video/rsx_vulkan_backend.c
            ${_acitr}/libs/video/rsx_writewatch.c
            ${_acitr}/libs/video/rsx_shader_spirv.cpp
            ${_acitr}/libs/input/touch_controls.c)              # on-screen touch controls (src/android/tod_touch.cpp)
        target_include_directories(tod_acitr PRIVATE
            ${_acitr} ${_acitr}/include ${_acitr}/libs/video ${_acitr}/libs/input "${PS3RECOMP_VULKAN_INCLUDE_DIR}")
        target_compile_definitions(tod_acitr PRIVATE _GNU_SOURCE PS3RECOMP_RSX_VULKAN PS3RECOMP_HAVE_ZLIB=1 TOD_ACITR)
        target_compile_options(tod_acitr PRIVATE -fno-strict-aliasing -ffp-contract=off -gline-tables-only
                               "-include${_acitr}/acitr_names.h")
        # As A Crack in Time's build: the translator id keys its SPIR-V cache entries to these sources.
        set(_acitr_spv "")
        foreach(_f libs/video/rsx_shader_spirv.cpp libs/video/rsx_shader_spirv.h)
            file(SHA256 "${_acitr}/${_f}" _h)
            string(APPEND _acitr_spv "${_h}")
        endforeach()
        string(SHA256 _acitr_spv "${_acitr_spv}")
        string(SUBSTRING "${_acitr_spv}" 0 23 _acitr_spv)
        set_source_files_properties(${_acitr}/libs/video/rsx_shader_spirv.cpp PROPERTIES COMPILE_DEFINITIONS
            "PS3RECOMP_HAVE_SPIRV_TRANSLATION=1;PS3RECOMP_SPIRV_TRANSLATOR_ID=\"${_acitr_spv}\"")
        target_link_libraries(tod_acitr PRIVATE SDL2::SDL2 glslang::glslang glslang::SPIRV)
        if(TARGET glslang::glslang-default-resource-limits)
            target_link_libraries(tod_acitr PRIVATE glslang::glslang-default-resource-limits)
        endif()
        target_compile_definitions(ps3recomp_runtime PRIVATE TOD_ACITR)
        # The runtime files this target compiles itself need it too: ppu_fs.cpp's file reads and ppu_loader.cpp's
        # vm_commit bracket themselves for the renderer's write watch (vm_watch.h, vm.h). Per file, so the lifted
        # code in the same target keeps its objects.
        set_property(SOURCE
            "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp" "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
            "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp" "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
            APPEND PROPERTY COMPILE_DEFINITIONS TOD_ACITR)
        target_link_libraries(${PROJECT_NAME} PRIVATE tod_acitr)
        message(STATUS "ToD: A Crack in Time's renderer built in (TOD_ACITR; RSX_RENDERER=tod for the runtime's own)")
    endif()
endif()
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE dbghelp user32 gdi32 winmm d3d12 dxgi)
    # Console program by default while bringing the port up (logs on stdout/stderr).
    # -DTOD_CONSOLE=OFF links a windowed program.
    option(TOD_CONSOLE "Link tod.exe as a console program" ON)
    if(NOT TOD_CONSOLE)
        target_link_options(${PROJECT_NAME} PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    endif()
endif()

# ---------------------------------------------------------------------------
# Button-prompt atlases (src/res/prompts, drawn by tools/prompt_atlas.py) as
# arrays in gen/prompts_data.h, for src/patches/prompts.cpp (as dod3 does).
# ---------------------------------------------------------------------------
set(_prompt_h "/* Generated from src/res/prompts by CMakeLists.txt. */\n")
foreach(_set IN ITEMS ps4 ps5 xbox switch keyboard)
    set(_png "${CMAKE_CURRENT_SOURCE_DIR}/src/res/prompts/${_set}.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_png}")
    file(READ "${_png}" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(APPEND _prompt_h "static const unsigned char kPromptPng_${_set}[] = {${_bytes}};\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/gen/prompts_data.h" CONTENT "${_prompt_h}" @ONLY)
# zlib (vcpkg zlib:x64-windows, already a runtime dependency) decodes the PNGs.
find_package(ZLIB REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE ZLIB::ZLIB)
# ---------------------------------------------------------------------------
# Compiler flags (same split as dod3: clang-cl matches the first branch)
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing)
elseif(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W3 /wd4100 /wd4244 /wd4267 /Zc:__cplusplus /experimental:c11atomics)
    target_compile_definitions(${PROJECT_NAME} PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The lifted TUs: warnings off, no fp contraction, /bigobj. On x86-64 clang-cl,
# TOD_X86_LEVEL (default x86-64-v3: AVX2/FMA/BMI) -- same rationale as
# DOD3_X86_LEVEL in dod3-recomp. main.cpp checks the CPU at start (TOD_X86_V3).
# /Zc:tlsGuards- drops the on-demand TLS guard on the lifted code's thread-local.
if(MSVC)
    set(_recomp_opts "/w;/bigobj")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        list(APPEND _recomp_opts "/Zc:tlsGuards-" "/clang:-fwrapv")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
            set(TOD_X86_LEVEL "x86-64-v3" CACHE STRING
                "-march for the lifted PPU code on x86-64 (empty: baseline x86-64)")
            if(TOD_X86_LEVEL)
                list(APPEND _recomp_opts "-march=${TOD_X86_LEVEL}"
                     "/clang:-ffp-contract=off" "/clang:-fno-math-errno")
                if(TOD_X86_LEVEL MATCHES "v3|v4|haswell|skylake|znver")
                    set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS TOD_X86_V3)
                endif()
            endif()
        endif()
    endif()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES COMPILE_OPTIONS "${_recomp_opts}")
else()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w;-ffp-contract=off;-fwrapv")
endif()

# TOD_PGO_PROFILE (OFF by default): clang -fprofile-instr-use=<.profdata> for the hot lifted PPU units only
# (TOD_PGO_UNITS, default ppu_recomp_002/003 = 76% of the main thread's guest time). Env TOD_PGO_PROFILE is the default
# (wt\logv2_build_rel.bat); empty / 0 / OFF = no PGO (the build is identical to the one without this block).
# Changing the value rebuilds only those units (+ relink). Stale profile: clang only warns (out-of-date) and drops it per function.
set(TOD_PGO_PROFILE "$ENV{TOD_PGO_PROFILE}" CACHE STRING "Path of a merged .profdata: -fprofile-instr-use on TOD_PGO_UNITS (empty/0/OFF = off)" FORCE)
set(TOD_PGO_UNITS "ppu_recomp_002;ppu_recomp_003" CACHE STRING "Lifted units that get TOD_PGO_PROFILE")
if(TOD_PGO_PROFILE AND NOT TOD_PGO_PROFILE MATCHES "^(0|OFF|off|NO|no)$" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if(NOT EXISTS "${TOD_PGO_PROFILE}")
        message(FATAL_ERROR "TOD_PGO_PROFILE=${TOD_PGO_PROFILE}: file not found")
    endif()
    file(TO_CMAKE_PATH "${TOD_PGO_PROFILE}" _pgo_prof)
    if(MSVC)
        set(_pgo_opts "/clang:-fprofile-instr-use=${_pgo_prof}" "-Wno-profile-instr-out-of-date" "-Wno-profile-instr-unprofiled")
    else()
        set(_pgo_opts "-fprofile-instr-use=${_pgo_prof}" "-Wno-profile-instr-out-of-date" "-Wno-profile-instr-unprofiled")
    endif()
    set(_pgo_n 0)
    foreach(_src IN LISTS RECOMP_SOURCES)
        get_filename_component(_pgo_name "${_src}" NAME_WE)
        if(_pgo_name IN_LIST TOD_PGO_UNITS)
            set_property(SOURCE "${_src}" APPEND PROPERTY COMPILE_OPTIONS ${_pgo_opts})
            set_property(SOURCE "${_src}" APPEND PROPERTY OBJECT_DEPENDS "${_pgo_prof}")
            math(EXPR _pgo_n "${_pgo_n}+1")
        endif()
    endforeach()
    message(STATUS "PGO profile:     ${_pgo_prof} on ${_pgo_n} unit(s)")
endif()

# PPU_INLINE_VM: the lifted loads/stores inline the runtime's fast path
# (ps3recomp/runtime/ppu/ppu_vm_fast.h), as in dod3.
option(TOD_INLINE_VM "Inline the guest-memory fast path into the lifted code" ON)
if(TOD_INLINE_VM)
    set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS PPU_INLINE_VM)
endif()
set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/ppu")

# tod.ini (the documented settings template) next to the executable, once: an
# existing copy (the player's edits) is never overwritten by a rebuild.
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/tod.ini"
            "-DDST=$<TARGET_FILE_DIR:${PROJECT_NAME}>/tod.ini"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/copy_if_missing.cmake"
    VERBATIM)

if(PS3_PGO_GEN AND MSVC)
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-resource-dir OUTPUT_VARIABLE _clang_res OUTPUT_STRIP_TRAILING_WHITESPACE)
    file(TO_CMAKE_PATH "${_clang_res}/lib/windows/clang_rt.profile-x86_64.lib" _pgo_rt)
    if(NOT EXISTS "${_pgo_rt}")
        message(FATAL_ERROR "PS3_PGO_GEN: ${_pgo_rt} not found")
    endif()
    target_link_libraries(${PROJECT_NAME} PRIVATE "${_pgo_rt}")
    target_compile_definitions(${PROJECT_NAME} PRIVATE TOD_PGO_GEN=1)
    message(STATUS "Training build:  counters in every file, runtime ${_pgo_rt}")
endif()

install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)
install(FILES tod.ini DESTINATION bin)
