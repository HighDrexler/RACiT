cmake_minimum_required(VERSION 3.20)
project(qfb
    VERSION 0.0.1
    LANGUAGES C CXX
    DESCRIPTION "Ratchet & Clank: Quest for Booty (PS3, BCES00301 European disc, EBOOT 1.01) recompiled for Windows (RACiT)"
)
# Modelled on dod3-recomp/CMakeLists.txt and the SDK's templates/project/CMakeLists.txt.
# The game's code is NOT in this repository: tools/lift_ppu.ps1 and tools/lift_spu.ps1 generate it from
# the user's own elf/<release>/EBOOT.ELF into recompiled/ and spu/ (see README.md, "Building from source").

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
# Quest for Booty: none of ToD's lifted-code patches (collision slot, aspect, combat log, spawn research, armor,
# UI transform/copy, difficulty, decrypter, photo camera) is applied: they rename ToD functions by their ToD
# addresses. Each comes back only with its QfB address (tools/qfb_match.py).
# SCREAM's sound start func_005DA3F0 (ToD func_006EC318) for the DualSense speaker (src/stubs/qfb_ds_sound.cpp),
# and the two camera finishers func_00481B60 / func_00481C78 (ToD func_005996D8) for photo mode's free camera
# (src/stubs/qfb_photo_cam.cpp). Found in whichever chunk the lift put them (tools/qfb_lift_rename.cmake).
include("${CMAKE_CURRENT_SOURCE_DIR}/tools/qfb_lift_rename.cmake")
# Which release this exe is recompiled from (src/qfb_release.h): one exe per release, as RACiT's BCES00511 build.
# NPUA80145 = the USA PlayStation Store release (the main build since 2026-12-14), BCES00301 = the European disc.
# RECOMP_DIR must be that release's lift (tools/lift_ppu.ps1 -Release).
set(QFB_RELEASE "NPUA80145" CACHE STRING "Quest for Booty release (title id) the lifted code comes from")
set_property(CACHE QFB_RELEASE PROPERTY STRINGS NPUA80145 BCES00301)
# The same functions per release (QFB_HEX_* in src/qfb_release.h): SCREAM play, camera finishers A and B.
if(QFB_RELEASE STREQUAL "NPUA80145")
    set(QFB_LIFT_RENAMES 005DA2D8 004819E0 00481AF8)
elseif(QFB_RELEASE STREQUAL "BCES00301")
    set(QFB_LIFT_RENAMES 005DA3F0 00481B60 00481C78)
else()
    message(FATAL_ERROR "QFB_RELEASE: unknown release ${QFB_RELEASE} (NPUA80145 or BCES00301)")
endif()
message(STATUS "QfB release:     ${QFB_RELEASE}")
qfb_lift_renames(RECOMP_SOURCES ${QFB_LIFT_RENAMES})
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
# TOD_CPU_COMPAT=ON: the version for processors without AVX2/FMA/BMI2 (Sandy/Ivy Bridge, AMD FX and older): everything for
# x86-64-v2, qfb_compat.exe. ps3recomp/runtime/platform/x86_no_avx2.h has the missing instructions' replacements, same bits.
option(TOD_CPU_COMPAT "Build for x86-64 CPUs without AVX2 (qfb_compat.exe)" OFF)
if(TOD_CPU_COMPAT)
    foreach(_l IN ITEMS PS3RECOMP_X86_LEVEL TOD_SPU_X86_LEVEL TOD_X86_LEVEL)
        set(${_l} "x86-64-v2" CACHE STRING "TOD_CPU_COMPAT" FORCE)
    endforeach()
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
        # Quest for Booty: no collision-ring patch (tied to ToD's SPU build). rz109 since 2026-12-17, as in ToD: float loops and
        # functions of the SPURS job modules run with the host's round-toward-zero float ops, the same bits, exact path for the
        # special cases (tools/rz109_apply.py works on any lifted module). RZ109=0 at run time = the exact path, RZ109_SKIP=<id>
        # per module. The audio synth module d941e2fd8ed9 (the same one as ToD's) is left alone.
        option(TOD_RZ109 "SPURS job modules: rz109 round-toward-zero float brackets (upstream release step)" ON)
        if(TOD_RZ109)
            set(_rz_n 0)
            foreach(_src IN LISTS SPU_LIFTED)
                get_filename_component(_dir "${_src}" DIRECTORY)
                get_filename_component(_img "${_dir}" NAME)
                if(NOT _img MATCHES "^jobmod_" OR _img MATCHES "d941e2fd8ed9")
                    continue()
                endif()
                set(_out "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.c")
                if(NOT EXISTS "${_out}" OR "${_src}" IS_NEWER_THAN "${_out}" OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" IS_NEWER_THAN "${_out}"
                   OR "${CMAKE_CURRENT_SOURCE_DIR}/tools/anim_fast_apply.py" IS_NEWER_THAN "${_out}")
                    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/gen/rz109/${_img}")
                    execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/rz109_apply.py" "${_src}" "${_out}"
                                    RESULT_VARIABLE _rz_rc OUTPUT_QUIET ERROR_QUIET)
                    if(NOT _rz_rc EQUAL 0)
                        message(WARNING "rz109: ${_img} failed (${_rz_rc}); the exact path is used")
                        file(REMOVE "${_out}")
                        continue()
                    endif()
                    # the animation job's 16-bit copy / blend loops, native (ANIM_FAST=0 at run time = the lifted loops)
                    if(EXISTS "${_out}")
                        execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/anim_fast_apply.py" "${_out}"
                                        RESULT_VARIABLE _rz_rc OUTPUT_QUIET)
                        if(NOT _rz_rc EQUAL 0)
                            message(FATAL_ERROR "anim_fast: ${_img} failed (${_rz_rc})")
                        endif()
                    endif()
                endif()
                if(NOT EXISTS "${_out}")   # nothing to bracket in this module: the original is used
                    continue()
                endif()
                configure_file("${_dir}/spu_recomp.h" "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.h" COPYONLY)
                list(TRANSFORM SPU_LIFTED REPLACE "^${_src}$" "${_out}")
                math(EXPR _rz_n "${_rz_n} + 1")
            endforeach()
            message(STATUS "rz109:           ${_rz_n} job module(s) patched")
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
set(PORT_SOURCES
    src/qfb_main.cpp                 # the runner (generic part of the ToD port's main.cpp)
    src/qfb_stubs.cpp                # no-op stand-ins for the ToD features host_input.cpp calls
    src/stubs/missing_hle.cpp        # imports the runtime lacks (+ QfB's libwebbrowser, cellFsGetDirectoryEntries)
    src/stubs/lua_eh.cpp             # Lua setjmp/longjmp (QfB 0x5601A8 / 0x6FF864)
    src/kernel/edgezlib_native.cpp   # Edge zlib inflate on the host (QfB push lr 0x6C2674)
    src/input/host_input.cpp         # keyboard, mouse, TOD_INPUT_SCRIPT into port 0
    src/input/qfb_dualsense.cpp      # DualSense Plus: adaptive triggers per weapon (QfB game state)
    src/stubs/qfb_ds_sound.cpp       # DualSense Plus: weapon shots on the controller speaker (func_005DA3F0)
    src/stubs/qfb_photo_cam.cpp      # photo mode: the free camera, the clock, Ratchet and the HUD (ACiT's rsx_photo.c)
    src/stubs/qfb_cine_skip.cpp      # START skips an in-engine cutscene (QFB_CINE_* in qfb_release.h)
    src/input/key_bindings.cpp
    src/settings.cpp                 # qfb.ini (TOD_INI) into the environment
    src/discord/discord_rpc.cpp      # Discord Rich Presence (own thread, named-pipe IPC, no SDK)
    src/discord/discord_level.cpp    # the location shown: the level archive the game opens
    src/ui/qfb_ui.cpp                # RACiT's Settings menu (ACiT's rsx_host_ui) on the D3D12 window
    src/ui/racit/rsx_host_ui.c       # QfB's copy of ACiT's menu
    src/ui/racit/rsx_photo.c         # QfB's copy of ACiT's photo mode
    src/patches/prompts.cpp          # button prompts in the pad's own glyphs + the R1/R2 swap of "Fire on R2" (ToD's; QfB's
                                     # button atlas font1/font.tp record 5 and the HUD tabs are byte-identical to ToD's)
)

add_executable(${PROJECT_NAME}
    ${PORT_SOURCES}
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${RECOMP_SOURCES}
    ${SPU_SOURCES}
    ${TOD_ICON_RC}
)

# The lifted SPU code: same x86-64 level as the PPU code (main.cpp checks the CPU);
# TOD_SPU_X86_LEVEL=x86-64-v2 for the old SSE4.1 build.
set(TOD_SPU_X86_LEVEL "x86-64-v3" CACHE STRING "-march for the lifted SPU code on x86-64")
if(SPU_SOURCES)
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
    # Quest for Booty: no ToD per-image RZ defines here (checked on ToD's builds only); the job modules use rz109 above.
    # -frounding-math: the code runs truncating (spu_helpers.h); without it the compiler works out constant expressions in
    # round to nearest and drops "times 1.0", one bit off or an uncleared word in a few places.
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
            set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2;-march=${TOD_SPU_X86_LEVEL};/clang:-fno-math-errno;/clang:-frounding-math")
        else()
            set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
        endif()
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
    target_link_options(${PROJECT_NAME} PRIVATE /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:qfb.pdb)
endif()

# lua_eh.cpp throws C++ exceptions through lifted code (Lua longjmp). /EHs, not
# /EHsc: with /EHsc extern "C" callees (ps3_indirect_call) are assumed not to
# throw and the catch can be optimised away. (Appended after the /Z7 block,
# which replaces COMPILE_OPTIONS.)
if(MSVC)
endif()
if(MSVC)
    set_property(SOURCE src/stubs/lua_eh.cpp APPEND PROPERTY COMPILE_OPTIONS /EHs /EHc-)  # /EHsc is in CMAKE_CXX_FLAGS: /EHs alone keeps c
endif()

# Which release this exe is recompiled from (QFB_RELEASE, set above; src/qfb_release.h).
# Only the sources that include it: a target-wide definition would recompile every lifted chunk.
set_property(SOURCE src/qfb_main.cpp src/stubs/lua_eh.cpp src/kernel/edgezlib_native.cpp src/stubs/qfb_cine_skip.cpp
             src/stubs/qfb_photo_cam.cpp src/stubs/qfb_ds_sound.cpp src/input/qfb_dualsense.cpp
             APPEND PROPERTY COMPILE_DEFINITIONS QFB_RELEASE=QFB_RELEASE_${QFB_RELEASE})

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
    
)
target_link_libraries(${PROJECT_NAME} PRIVATE ps3recomp_runtime)
# The Settings menu takes SDL's event and key types (src/ui/qfb_ui.cpp); SDL2 is already the pad's library.
find_package(SDL2 REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE SDL2::SDL2)
target_include_directories(${PROJECT_NAME} PRIVATE "${PS3RECOMP_DIR}/libs/codec")   # stb_image_write.h (photo mode)
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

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
# Button-prompt atlases (src/res/prompts) as arrays in gen/prompts_data.h, for src/patches/prompts.cpp (as rac-tod).
set(_prompt_h "/* Generated from src/res/prompts by CMakeLists.txt. */\n")
foreach(_set IN ITEMS ps4 ps5 xbox switch keyboard)
    set(_png "${CMAKE_CURRENT_SOURCE_DIR}/src/res/prompts/${_set}.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_png}")
    file(READ "${_png}" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(APPEND _prompt_h "static const unsigned char kPromptPng_${_set}[] = {${_bytes}};\n")
endforeach()
foreach(_set IN ITEMS ps4 ps5 xbox switch)   # RACiT 12/20: the HUD's pad pictures (tools/pad_pictures.py)
    set(_png "${CMAKE_CURRENT_SOURCE_DIR}/src/res/prompts/pads_${_set}.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_png}")
    file(READ "${_png}" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(APPEND _prompt_h "static const unsigned char kPadsPng_${_set}[] = {${_bytes}};\n")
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
                if(TOD_CPU_COMPAT)      # fma() inline and exact, not the C library's (x86_no_avx2.h)
                    list(APPEND _recomp_opts "/FI${PS3RECOMP_DIR}/runtime/platform/x86_no_avx2.h")
                    set_property(SOURCE src/qfb_main.cpp APPEND PROPERTY COMPILE_DEFINITIONS TOD_X86_V2)
                    set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME qfb_compat)
                endif()
                if(TOD_X86_LEVEL MATCHES "v3|v4|haswell|skylake|znver")
                    set_property(SOURCE src/qfb_main.cpp APPEND PROPERTY COMPILE_DEFINITIONS TOD_X86_V3)
                endif()
            endif()
        endif()
    endif()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES COMPILE_OPTIONS "${_recomp_opts}")
else()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w;-ffp-contract=off;-fwrapv")
endif()

# PPU_INLINE_VM: the lifted loads/stores inline the runtime's fast path
# (ps3recomp/runtime/ppu/ppu_vm_fast.h), as in dod3.
option(TOD_INLINE_VM "Inline the guest-memory fast path into the lifted code" ON)
if(TOD_INLINE_VM)
    set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS PPU_INLINE_VM)
endif()
set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/ppu")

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
