# Tools of Destruction for Android (arm64): libtod.so, the second game of the
# RACiT Android app (com.racit.android.independent, beside A Crack in Time's
# libmain.so). Built with the NDK by android/build-tod-android.ps1; the APK is
# packaged by the RACiT Android checkout (its scripts/build-android.ps1 -WithTod).
#
# Inputs:
#   RACIT_ANDROID_ROOT  the RACiT Android checkout: tools/SDL2-src (the SDL2 the
#                       APK ships, libSDL2.so: built here only to link against),
#                       tools/glslang-src, tools/Vulkan-Headers
#   TOD_LIFT_ROOT       the folder holding recompiled/ and spu/ (the lift of the
#                       developer's own USA EBOOT; never committed)
cmake_minimum_required(VERSION 3.22)
project(tod_android C CXX)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "android/CMakeLists.txt is the arm64-v8a Android build (NDK toolchain file)")
endif()
foreach(_v RACIT_ANDROID_ROOT TOD_LIFT_ROOT)
    if(NOT ${_v} OR NOT EXISTS "${${_v}}")
        message(FATAL_ERROR "Pass -D${_v}=<folder> (see the header of this file)")
    endif()
    get_filename_component(${_v} "${${_v}}" ABSOLUTE)
endforeach()
get_filename_component(TOD_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
message(STATUS "ToD source:      ${TOD_ROOT}")
message(STATUS "RACiT Android:   ${RACIT_ANDROID_ROOT}")
message(STATUS "ToD lift:        ${TOD_LIFT_ROOT}")

# ---- SDL2 (window, input, audio, Vulkan surface): the same source as the APK's libSDL2.so
set(SDL_SHARED ON  CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST   OFF CACHE BOOL "" FORCE)
add_subdirectory("${RACIT_ANDROID_ROOT}/tools/SDL2-src" "${CMAKE_BINARY_DIR}/SDL2")

# ---- glslang: HLSL -> SPIR-V for the RSX shader decompilers (as the RACiT build)
set(ENABLE_OPT              OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL             ON  CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS           OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL  OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL          OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS       OFF CACHE BOOL "" FORCE)
add_subdirectory("${RACIT_ANDROID_ROOT}/tools/glslang-src" "${CMAKE_BINARY_DIR}/glslang" EXCLUDE_FROM_ALL)
foreach(t glslang SPIRV glslang-default-resource-limits)
    if(TARGET ${t} AND NOT TARGET glslang::${t})
        add_library(glslang::${t} ALIAS ${t})
    endif()
endforeach()

# ---- code generation (the RACiT Android build's, android/app/src/main/cpp/CMakeLists.txt)
# Every 64-bit Android CPU (plain ARMv8.0 with outlined LSE atomics) unless RACIT_MARCH says otherwise;
# scheduled for the big cores. No frame pointer, errno or stack canaries (as the Windows build).
if(NOT "$ENV{RACIT_MARCH}" STREQUAL "")
    add_compile_options(-march=$ENV{RACIT_MARCH})
else()
    add_compile_options(-march=armv8-a -moutline-atomics)
endif()
add_compile_options(-mtune=cortex-a715)
add_compile_options(-fomit-frame-pointer -fno-math-errno -fno-stack-protector)
add_compile_options("SHELL:-mllvm -capture-tracking-max-uses-to-explore=100000")
# Profile-guided build (as A Crack in Time's RACIT_PGO): the environment's TOD_ANDROID_PGO at the first configure, kept in the
# cache. "gen" = instrumented (counters to <files>/tod/pgo_tod_*.profraw every 20 s, src/android/tod_android.cpp),
# <file>.profdata = built with a merged run, empty = neither. One state folder for each.
set(TOD_ANDROID_PGO "$ENV{TOD_ANDROID_PGO}" CACHE STRING "gen, or a merged .profdata, or empty")
if(TOD_ANDROID_PGO STREQUAL "gen")
    add_compile_options(-fprofile-generate "SHELL:-mllvm -disable-vp=true")
    add_compile_definitions(TOD_PGO_GEN)
    add_link_options(-fprofile-generate)
elseif(TOD_ANDROID_PGO)
    if(NOT EXISTS "${TOD_ANDROID_PGO}")
        message(FATAL_ERROR "TOD_ANDROID_PGO=${TOD_ANDROID_PGO}: file not found")
    endif()
    add_compile_options("-fprofile-use=${TOD_ANDROID_PGO}" -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date
                        -Wno-backend-plugin "SHELL:-mllvm -pgso=false")
    add_link_options("-fprofile-use=${TOD_ANDROID_PGO}")
endif()
message(STATUS "Profile-guided:  ${TOD_ANDROID_PGO}")
# No build-machine paths (the user name) in __FILE__ strings of the library.
foreach(_root "${TOD_ROOT}" "${TOD_LIFT_ROOT}" "${RACIT_ANDROID_ROOT}" "${CMAKE_BINARY_DIR}")
    add_compile_options("-fmacro-prefix-map=${_root}=.")
endforeach()
add_link_options(-Wl,-Bsymbolic -Wl,-z,max-page-size=16384)

# ---- the game -------------------------------------------------------------------------
set(PS3RECOMP_X86_LEVEL "" CACHE STRING "" FORCE)                 # no -march=x86-64-v3 on arm64
set(PS3RECOMP_VULKAN_INCLUDE_DIR "${RACIT_ANDROID_ROOT}/tools/Vulkan-Headers/include" CACHE PATH "" FORCE)
set(RECOMP_DIR "${TOD_LIFT_ROOT}/recompiled" CACHE PATH "" FORCE)
set(SPU_DIR    "${TOD_LIFT_ROOT}/spu"        CACHE PATH "" FORCE)
set(TOD_SYMBOLS OFF CACHE BOOL "" FORCE)                          # Windows /Z7 switch; Android keeps -g below
# rz109 (round-toward-zero float brackets in the SPURS job modules), the raw collision images' RZ mode, the native
# collision engine (TOD_COLL_SYNC) and the anim fast paths run as on Windows: their SSE comes from
# ps3recomp/runtime/platform/x86_sse_portable.h (held to the x86 instructions by its test), MXCSR maps onto FPCR.
set(TOD_RZ109 ON CACHE BOOL "" FORCE)
set(TOD_WID1_RZ OFF CACHE BOOL "" FORCE)                          # its module copy is not patched (as on Windows)
# Native collision on the lifted images (2026-12-18: the 12/11 stall is fixed, rac-tod-android ANDROID_HANDOFF "round 3").
# Opt in with -DTOD_ANDROID_COLL_LIFTED=ON; at run time it stays off until SPU_COLL_SYNC=2 (compare) or =1 (speed).
option(TOD_ANDROID_COLL_LIFTED "Android: build the native collision driver on the lifted images" OFF)
set(TOD_COLL_LIFTED ${TOD_ANDROID_COLL_LIFTED} CACHE BOOL "" FORCE)
if(NOT DEFINED Python3_EXECUTABLE AND DEFINED ENV{TOD_PYTHON})
    set(Python3_EXECUTABLE "$ENV{TOD_PYTHON}")
endif()
add_subdirectory("${TOD_ROOT}" "${CMAKE_BINARY_DIR}/tod")

# The recording build leaves the counters out of the units of lifted game code (ppu_recomp_00x): with them clang needs 11-14 GB and more
# than half an hour a unit. That code has not changed since tod_0327: merge its counts (func_*) from there (2026-12-28).
if(TOD_ANDROID_PGO STREQUAL "gen")
    get_target_property(_tod_src tod SOURCES)
    list(FILTER _tod_src INCLUDE REGEX "ppu_recomp_00[0-9]\\.cpp$")
    set_property(SOURCE ${_tod_src} TARGET_DIRECTORY tod APPEND PROPERTY COMPILE_OPTIONS "-fno-profile-generate")
    list(LENGTH _tod_src _n)
    message(STATUS "Recording build: no counters in ${_n} units of game code")
endif()
