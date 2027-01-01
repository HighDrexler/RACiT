cmake_minimum_required(VERSION 3.20)
project(qfb
    VERSION 0.0.1
    LANGUAGES C CXX
    DESCRIPTION "Ratchet & Clank: Quest for Booty (PS3, BCES00301 European disc, EBOOT 1.01) recompiled for Windows (RACiT)"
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
# Android: no photo mode (its camera hooks stay unrenamed), and the job library's wait tick and "done yet?" check
# (QFB_HEX_JOB_TICK / _DONE: ToD's func_005AC4F8 / func_007E5AA8) for src/android/tod_cpus.cpp.
set(QFB_LONG_WAITS OFF)
if(QFB_RELEASE STREQUAL "NPUA80145")
    set(QFB_LIFT_RENAMES 005DA2D8 004819E0 00481AF8)
    if(ANDROID)
        # 0.3.39: + the main thread's two long job-status waits, func_004FA508 / func_004A8DF0 (src/android/tod_cpus.cpp,
        # QFB_LONG_WAITS; EU twins not looked up). Both are in chunk 002: changing this list recompiles it (~7 min).
        set(QFB_LIFT_RENAMES 005DA2D8 00493AF0 006C3FB8 004FA508 004A8DF0)
        set(QFB_LONG_WAITS ON)
    endif()
elseif(QFB_RELEASE STREQUAL "BCES00301")
    set(QFB_LIFT_RENAMES 005DA3F0 00481B60 00481C78)
    if(ANDROID)
        set(QFB_LIFT_RENAMES 005DA3F0 00493C70 006C40D0)
    endif()
else()
    message(FATAL_ERROR "QFB_RELEASE: unknown release ${QFB_RELEASE} (NPUA80145 or BCES00301)")
endif()
# RACiT Android (2026-12-20): native synchronous collision, ToD Android's engine (spu_coll_sync.c, src/stubs/coll_sync.cpp:
# SPU_COLL_SYNC) on Quest for Booty's own lifted collision images. Found offline: the submit
# function ToD func_004A34E0 = US func_00389D78 (four of its callers' twins call it), its TOC slots -0x35C0 (record 0x36E4,
# claim 0x36C0, flag 0x373C); igcollspu's tables -0x480 (0x13480, line 0x13600), the ring entry's brsl 12BEC -> 126D4
# (return 0x126D8, entry func_00011D80); igCollBroadSpu's ticket func_2640 -> func_2638. US only (EU twins not looked up).
# The run-time default stays 0 (the raw SPUs) until a SPU_COLL_SYNC = 2 run (native on a copy + the raw SPUs + byte compare)
# has been clean on a device: qfb.ini SPU_COLL_SYNC = 2 / 1 turns it on.
if(ANDROID AND QFB_RELEASE STREQUAL "NPUA80145")
    option(TOD_COLL_SYNC "Native synchronous collision slot (SPU_COLL_SYNC at run time)" ON)
else()
    set(TOD_COLL_SYNC OFF)
endif()
set(QFB_COLL_RING_FN "")
if(TOD_COLL_SYNC)
    list(APPEND QFB_LIFT_RENAMES 00389D78 003893F8)   # 0.3.40: 003893F8 = the wait for a ring ticket, the main thread helps (coll_sync.cpp)
    set(QFB_COLL_PPU_DEFS COLL_SUBMIT=func_00389D78 COLL_SUBMIT_LIFTED=func_00389D78_lifted COLL_RING_WAIT=func_003893F8 COLL_RING_WAIT_LIFTED=func_003893F8_lifted
        COLL_TOC_REC=0x36E4 COLL_TOC_CLAIM=0x36C0 COLL_TOC_FLAG=0x373C)
    set(QFB_COLL_SPU_DEFS COLL_111_TAB=0x13480u COLL_111_LINE=0x13600u COLL_111_LINK=0x126D8u
        COLL_110_ENTRY=igCollBroadSpu_spu_func_00002638 COLL_111_ENTRY=igcollspu_spu_func_00011D80 COLL_SYNC_ANDROID_DEFAULT=1
        COLL_111_EA_LO=0x00010000u COLL_111_EA_HI=0xE0000000u
        # 0.3.39: ring tickets inline on the raw 110 thread (SPU_COLL_RING=3, qfb.ini; 0 = off). The ring bases are the first words
        # of igCollBroadSpu LS 0x2ACB0 / 0x2ACC0 (func_8D0 / 9E0); the mode is read at the first collision submit, after qfb.ini.
        COLL_RING_LS_A=0x2ACB0u COLL_RING_LS_B=0x2ACC0u COLL_RING_LAZY=1 COLL_RING_ANDROID_DEFAULT=3
        # 0.3.40: ring tickets work on the raw thread's own LS (no 256 KB copy a ticket, and the shared-result pointer 0x2ACE0 of records
        # with flag bit 0 moves on as on the raw SPU; on a copy it stayed put). SPU_COLL_INLINE_DIRECT=0 = the 0.3.39 copy.
        COLL_RING_DIRECT_DEFAULT=1
        # 0.3.40: the main thread's private LS is kept until a special ticket changes the object tables (SPU_COLL_SYNC_STATE=0 = off)
        COLL_STATE_GEN=1)
    set(QFB_COLL_RING_FN 00002638)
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
# The runtime's TOD_DT_DIAG=3 names the title's job-wait backoff function (sys_timer.c; ToD's 005AC4F8 by default): QfB's.
if(QFB_RELEASE STREQUAL "BCES00301")
    target_compile_definitions(ps3recomp_runtime PRIVATE PS3_DT_BACKOFF_HEX=00493C70)
else()
    target_compile_definitions(ps3recomp_runtime PRIVATE PS3_DT_BACKOFF_HEX=00493AF0)
endif()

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
# The native collision engine's copy of the two collision images (k_l2_bin110 / 111): QfB's own, from SPU_DIR/images
# (game data, generated into the build folder at configure time; as rac-tod-android's CMakeLists.txt).
set(COLL_IMG_DIR "")
if(TOD_COLL_SYNC)
    set(_cb110 "${SPU_DIR}/images/igCollBroadSpu.bin")
    set(_cb111 "${SPU_DIR}/images/igcollspu.bin")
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
        message(STATUS "TOD_COLL_SYNC:   native collision on QfB's lifted images (SPU_COLL_SYNC = 2 / 1 in qfb.ini)")
    else()
        message(STATUS "TOD_COLL_SYNC:   collision images not in ${SPU_DIR}/images: native collision OFF")
        set(TOD_COLL_SYNC OFF)
    endif()
endif()
option(PORT_ENABLE_SPU "Compile and register the title's lifted SPU images" ON)
set(SPU_SOURCES "")
if(PORT_ENABLE_SPU)
    file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
    if(SPU_LIFTED)
        list(LENGTH SPU_LIFTED SPU_IMAGE_COUNT)
        message(STATUS "Lifted SPU:      ${SPU_IMAGE_COUNT} image(s)")
        # Native collision (TOD_COLL_SYNC, Android US): the hook at the top of igCollBroadSpu's ticket function (QfB func_2638,
        # ToD func_2640) that captures the sync slot's entry registers (spu_ring_enter); patched copy in build/gen/ring.
        set(COLL_RING_PATCHED "")
        if(TOD_COLL_SYNC)
            include("${CMAKE_CURRENT_SOURCE_DIR}/tools/coll_ring_patch.cmake")
            set(orig_igCollBroadSpu "${SPU_DIR}/igCollBroadSpu/spu_recomp.c")
            if(EXISTS "${orig_igCollBroadSpu}")
                coll_ring_patch("${orig_igCollBroadSpu}" "${CMAKE_BINARY_DIR}/gen/ring/igCollBroadSpu" COLL_RING_PATCHED ${QFB_COLL_RING_FN})
                list(TRANSFORM SPU_LIFTED REPLACE "^${orig_igCollBroadSpu}$" "${COLL_RING_PATCHED}")
            endif()
        endif()
        # Quest for Booty on Windows: no collision-ring patch. rz109 since 2026-12-17, as in ToD: float loops and
        # functions of the SPURS job modules run with the host's round-toward-zero float ops, the same bits, exact path for the
        # special cases (tools/rz109_apply.py works on any lifted module). RZ109=0 at run time = the exact path, RZ109_SKIP=<id>
        # per module. The audio synth module d941e2fd8ed9 (the same one as ToD's) is left alone.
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
            # RACiT QfB Android 0.3.40: one range check for a run of float ops, and brackets for loops with few float ops (rz109_apply.py)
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
                    # RACiT Android (ToD Android 0.3.9/0.3.14): the delay-loop rewrite (tools/spu_delay_elide.py, in place,
                    # idempotent) on every regenerated copy
                    if(ANDROID AND EXISTS "${_out}")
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
        # RACiT Android (ToD Android 2026-12-20): register-promoted copies of the dynamic overlays (tools/spu_promote_copy.py ->
        # build/gen/promote/<img>): SPU registers in C locals instead of ctx->gpr[] around each local-store access. QfB's audio
        # synth overlay (dynovl_008A9B80635E2FAA) is ToD's. SPU_PROMOTE_CHECK=<n> compares the twins at run time.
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
            set(_animc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_d477fb4f8559_e2F78_at0094A480/spu_recomp.c")
            if(EXISTS "${_animc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/anim_fast_apply.py" "${_animc}" RESULT_VARIABLE _an_rc OUTPUT_VARIABLE _an_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _an_out "${_an_out}")
                message(STATUS "animation job:   native loops, result ${_an_rc} (${_an_out})")
            endif()
            # 2026-12-28: the bone loop the main thread waits for most (4.3 times as fast on the Thor)
            set(_bonec "${CMAKE_BINARY_DIR}/gen/tail/jobmod_c3d55ec10679_e31E0_at00969380/spu_recomp.c")
            if(EXISTS "${_bonec}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/bone_fast_apply.py" "${_bonec}" RESULT_VARIABLE _bo_rc OUTPUT_VARIABLE _bo_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _bo_out "${_bo_out}")
                message(STATUS "bone job:        native loop, result ${_bo_rc} (${_bo_out})")
            endif()
            # 2026-12-29: the triangle job's vertex and winding loops (the lifted ones never took their batched path: a marker in the fourth word)
            set(_trimc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_0e9b352c5302_e1CD8_at0096FF80/spu_recomp.c")
            if(EXISTS "${_trimc}")
                execute_process(COMMAND "${TOD_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/trim_fast_apply.py" "${_trimc}" RESULT_VARIABLE _tr_rc OUTPUT_VARIABLE _tr_out)
                string(REGEX MATCH "ok: [0-9]+ loops|already applied|no known loop" _tr_out "${_tr_out}")
                message(STATUS "triangle job:    native loops, result ${_tr_rc} (${_tr_out})")
            endif()
            # 2026-12-29: the animation job's matrix loop, a bone a pass, without the call and its ~160 register moves
            set(_matc "${CMAKE_BINARY_DIR}/gen/tail/jobmod_d477fb4f8559_e2F78_at0094A480/spu_recomp.c")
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

if(ANDROID)
    # RACiT Android (android/CMakeLists.txt): the Windows-only host parts stay out -- the Settings menu and photo mode over
    # the D3D12 window (qfb_ui.cpp, rsx_host_ui.c, rsx_photo.c, the photo camera hooks) and the Discord pipe. src/android/
    # (Tools of Destruction Android's, rac-tod-android 0.3.35) stands in for what the rest of the port calls in them.
    list(REMOVE_ITEM PORT_SOURCES
         src/ui/qfb_ui.cpp src/ui/racit/rsx_host_ui.c src/ui/racit/rsx_photo.c src/stubs/qfb_photo_cam.cpp
         src/discord/discord_rpc.cpp src/discord/discord_level.cpp)
    list(APPEND PORT_SOURCES
         src/android/tod_android.cpp       # files folder, log to logcat / log.txt, settings, JNI
         src/android/tod_cpus.cpp          # which core each thread runs on; the main thread's waits for SPU jobs
         src/android/tod_android_ui.cpp    # what qfb_ui.cpp & co. provide on Windows (save picker, dialogs, stubs)
         src/android/tod_win_extra.cpp     # GetAsyncKeyState over SDL (tod_win_extra.h)
         src/android/tod_companion.cpp     # the dual-screen companion's NativeBridge (RACiT app)
         src/android/tod_touch.cpp)        # on-screen touch controls into port 0 (src/acitr touch_controls.c)
    if(QFB_LONG_WAITS)   # func_004FA508 / func_004A8DF0 (the lift's own are renamed _lifted above)
        set_property(SOURCE src/android/tod_cpus.cpp APPEND PROPERTY COMPILE_DEFINITIONS QFB_LONG_WAITS=1)
    endif()
    if(TOD_COLL_SYNC)   # native collision: func_00389D78 (the lift's own is renamed func_00389D78_lifted above)
        list(APPEND PORT_SOURCES src/stubs/coll_sync.cpp)
        set_property(SOURCE src/stubs/coll_sync.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${QFB_COLL_PPU_DEFS})
    endif()
    # libqfb.so: SDLActivity (QfbActivity in the RACiT app) loads it and calls SDL_main.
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
    # Quest for Booty: no ToD per-image RZ defines here on Windows (checked on ToD's builds only); the job modules use rz109
    # above. Android takes ToD Android's set (rac-tod-android CMakeLists.txt, 0.3.35): the same SPU programs or the same kind.
    if(ANDROID)
        # The lifted code reaches g_spu_trampoline_fn through a per-context pointer, not the TLS resolver (SPU_TF_CTX).
        option(TOD_SPU_TF_CTX "Lifted SPU code: trampoline slot through the context, not a TLS resolver call" ON)
        if(TOD_SPU_TF_CTX)
            set(_tf_src ${SPU_SOURCES})
            list(FILTER _tf_src EXCLUDE REGEX "spu_coll_sync[.]c$")
            set_property(SOURCE ${_tf_src} APPEND PROPERTY COMPILE_DEFINITIONS SPU_TF_CTX)
        endif()
        # No local-store diagnostics on the hot path, separate-storage hint (spu_context.h), lifted images only.
        option(TOD_SPU_LS_FAST "Android: lifted SPU images without local-store diagnostics, with the separate-storage hint" ON)
        if(TOD_SPU_LS_FAST)
            set(_ls_src ${SPU_SOURCES})
            list(FILTER _ls_src INCLUDE REGEX "/spu_recomp[.]c$")
            set_property(SOURCE ${_ls_src} APPEND PROPERTY COMPILE_DEFINITIONS SPU_LS_DIAG=0 SPU_LS_SEPARATE=1)
        endif()
        # The audio synth's DSP images (NextSynth: ToD's same overlay and job module): host float ops on the synth's
        # thread, without a thread-local flag per op (spu_helpers.h SPU_FAST_FP_TLS + SPU_FAST_FP_ALWAYS).
        file(GLOB _synth_dirs LIST_DIRECTORIES true "${SPU_DIR}/dynovl_008A9B80635E2FAA" "${SPU_DIR}/jobmod_d941e2fd8ed9_*")
        foreach(_sd IN LISTS _synth_dirs)
            get_filename_component(_img "${_sd}" NAME)
            set(_isrc "${_sd}/spu_recomp.c")
            set(_ipro "${CMAKE_BINARY_DIR}/gen/promote/${_img}/spu_recomp.c")
            set(_irz "${CMAKE_BINARY_DIR}/gen/rz109/${_img}/spu_recomp.c")
            set(_itl "${CMAKE_BINARY_DIR}/gen/tail/${_img}/spu_recomp.c")
            if(_itl IN_LIST SPU_SOURCES)
                set(_isrc "${_itl}")
            elseif(_ipro IN_LIST SPU_SOURCES)
                set(_isrc "${_ipro}")
            elseif(_irz IN_LIST SPU_SOURCES)
                set(_isrc "${_irz}")
            endif()
            if(EXISTS "${_isrc}")
                set_property(SOURCE "${_isrc}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_FAST_FP_TLS SPU_FAST_FP_ALWAYS SPU_FAST_FP_FZ)
                message(STATUS "synth fast FP:   ${_img}")
            endif()
        endforeach()
        # The two raw collision SPU images: host float ops in round-toward-zero mode (the SPU's own single-precision
        # rounding), always (SPU_RZ_FP_ALWAYS: no thread-local flag per op in the dlopen'ed library).
        option(TOD_SPU_RZ_FP "Collision SPU images: host float ops in round-toward-zero mode instead of the exact FP path" ON)
        if(TOD_SPU_RZ_FP)
            foreach(img IN ITEMS igCollBroadSpu igcollspu)
                if(EXISTS "${SPU_DIR}/${img}/spu_recomp.c")
                    set_property(SOURCE "${SPU_DIR}/${img}/spu_recomp.c" APPEND PROPERTY COMPILE_DEFINITIONS SPU_RZ_FP_TLS SPU_RZ_FP_ALWAYS)
                endif()
            endforeach()
            if(COLL_RING_PATCHED)   # igCollBroadSpu's hooked copy
                set_property(SOURCE "${COLL_RING_PATCHED}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_RZ_FP_TLS SPU_RZ_FP_ALWAYS)
            endif()
        endif()
        if(TOD_COLL_SYNC)   # the engine runs the images' code: the same float mode, QfB's addresses, the image bytes
            set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY COMPILE_DEFINITIONS
                         SPU_RZ_FP_TLS SPU_RZ_FP_ALWAYS ${QFB_COLL_SPU_DEFS})
            set_property(SOURCE "${PS3RECOMP_DIR}/runtime/spu/spu_coll_sync.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${COLL_IMG_DIR}")
        endif()
    endif()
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
    # ToD's profile (tod_0327) was taken with native collision off: this file is built without it (as ToD Android since 0.3.29).
    # Quest for Booty's own profile (qfb_*.profdata, taken with it on) is used here too.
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
             src/android/tod_cpus.cpp src/android/tod_companion.cpp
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
if(NOT TARGET SDL2::SDL2)   # Android: android/CMakeLists.txt builds SDL2 from source (the APK's libSDL2.so)
    find_package(SDL2 REQUIRED)
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE SDL2::SDL2)
target_include_directories(${PROJECT_NAME} PRIVATE "${PS3RECOMP_DIR}/libs/codec")   # stb_image_write.h (photo mode)
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

if(ANDROID)
    target_link_libraries(${PROJECT_NAME} PRIVATE log android)
    # The port's host code was written against <windows.h>: src/android/winshim/windows.h and the force-included
    # tod_win_extra.h give it the runtime's compat layer plus the few calls it adds (keys over SDL, no desktop).
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/android/winshim)
    set_property(SOURCE ${PORT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS "-include${CMAKE_CURRENT_SOURCE_DIR}/src/android/tod_win_extra.h")
    # Line tables for the host code (crash and profile reports); stripped in the APK, the .debug copy stays outside.
    set_property(SOURCE ${PORT_SOURCES} ${PS3RECOMP_SCAFFOLD} APPEND PROPERTY COMPILE_OPTIONS -gline-tables-only)

    # A Crack in Time's Android renderer in place of the runtime's draw engine and Vulkan engine, as in Tools of
    # Destruction Android (src/acitr/SOURCE.txt: the files as ACiT's Android tree has them, every global name
    # acitr_-prefixed). RSX_RENDERER=tod at run time keeps the runtime's renderer.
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
        set_property(SOURCE
            "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp" "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
            "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp" "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
            APPEND PROPERTY COMPILE_DEFINITIONS TOD_ACITR)
        target_link_libraries(${PROJECT_NAME} PRIVATE tod_acitr)
        message(STATUS "QfB: A Crack in Time's renderer built in (TOD_ACITR; RSX_RENDERER=tod for the runtime's own)")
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
# Button-prompt atlases (src/res/prompts) as arrays in gen/prompts_data.h, for src/patches/prompts.cpp (as rac-tod).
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
