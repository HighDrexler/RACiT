# Quest for Booty for Android (arm64): libqfb.so, the third game of the RACiT
# Android app (com.racit.android.independent, beside A Crack in Time's libmain.so
# and Tools of Destruction's libtod.so). Built with the NDK by
# android/build-qfb-android.ps1; the APK is packaged by the RACiT Android checkout.
# The Android parts (src/android, src/acitr, the runtime's Android paths) are
# Tools of Destruction Android's (rac-tod-android, 0.3.35), the same engine.
#
# Inputs:
#   RACIT_ANDROID_ROOT  the RACiT Android checkout: tools/SDL2-src (the SDL2 the
#                       APK ships, libSDL2.so: built here only to link against),
#                       tools/glslang-src, tools/Vulkan-Headers
#   QFB_RECOMP_DIR      the PPU lift of the release (ppu_recomp.h + ppu_recomp_*.cpp;
#                       the developer's own EBOOT, never committed)
#   QFB_SPU_DIR         the SPU lift (<image>/spu_recomp.c, registries, images/)
#   QFB_RELEASE         NPUA80145 (USA PlayStation Store, the main build) or BCES00301
cmake_minimum_required(VERSION 3.22)
project(qfb_android C CXX)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "android/CMakeLists.txt is the arm64-v8a Android build (NDK toolchain file)")
endif()
foreach(_v RACIT_ANDROID_ROOT QFB_RECOMP_DIR QFB_SPU_DIR)
    if(NOT ${_v} OR NOT EXISTS "${${_v}}")
        message(FATAL_ERROR "Pass -D${_v}=<folder> (see the header of this file)")
    endif()
    get_filename_component(${_v} "${${_v}}" ABSOLUTE)
endforeach()
get_filename_component(TOD_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
message(STATUS "QfB source:      ${TOD_ROOT}")
message(STATUS "RACiT Android:   ${RACIT_ANDROID_ROOT}")
message(STATUS "QfB PPU lift:    ${QFB_RECOMP_DIR}")
message(STATUS "QfB SPU lift:    ${QFB_SPU_DIR}")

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
# cache. "gen" = instrumented (counters to <files>/qfb/pgo_qfb_*.profraw every 20 s, src/android/tod_android.cpp),
# <file>.profdata = built with a merged run, empty = neither. One state folder for each.
set(TOD_ANDROID_PGO "$ENV{QFB_ANDROID_PGO}" CACHE STRING "gen, or a merged .profdata, or empty")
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
foreach(_root "${TOD_ROOT}" "${QFB_RECOMP_DIR}" "${QFB_SPU_DIR}" "${RACIT_ANDROID_ROOT}" "${CMAKE_BINARY_DIR}")
    add_compile_options("-fmacro-prefix-map=${_root}=.")
endforeach()
add_link_options(-Wl,-Bsymbolic -Wl,-z,max-page-size=16384)

# ---- the game -------------------------------------------------------------------------
set(PS3RECOMP_X86_LEVEL "" CACHE STRING "" FORCE)                 # no -march=x86-64-v3 on arm64
set(PS3RECOMP_VULKAN_INCLUDE_DIR "${RACIT_ANDROID_ROOT}/tools/Vulkan-Headers/include" CACHE PATH "" FORCE)
set(RECOMP_DIR "${QFB_RECOMP_DIR}" CACHE PATH "" FORCE)
set(SPU_DIR    "${QFB_SPU_DIR}"    CACHE PATH "" FORCE)
set(QFB_RELEASE "NPUA80145" CACHE STRING "Quest for Booty release (title id) the lift comes from")
set(TOD_SYMBOLS OFF CACHE BOOL "" FORCE)                          # Windows /Z7 switch; Android keeps -g below
# rz109 (round-toward-zero float brackets in the SPURS job modules) runs as in ToD Android; the SSE it uses comes from
# ps3recomp/runtime/platform/x86_sse_portable.h. ToD's native collision driver (coll_sync.cpp, spu_coll_sync.c) is built with
# QfB's addresses (root CMakeLists.txt TOD_COLL_SYNC, US only); off at run time until qfb.ini says SPU_COLL_SYNC = 2 / 1.
set(TOD_RZ109 ON CACHE BOOL "" FORCE)
if(NOT DEFINED Python3_EXECUTABLE AND DEFINED ENV{TOD_PYTHON})
    set(Python3_EXECUTABLE "$ENV{TOD_PYTHON}")
endif()
add_subdirectory("${TOD_ROOT}" "${CMAKE_BINARY_DIR}/qfb")
