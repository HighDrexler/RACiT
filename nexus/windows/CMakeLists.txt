# Windows build (personal use): the same game project as Linux/Android, with
# SDL2 for window/input/audio and the Vulkan RSX backend. Cross-compiled from
# Linux with tools/zig-win/toolchain.cmake, or built natively with clang.
cmake_minimum_required(VERSION 3.22)
project(nexus_windows C CXX)

get_filename_component(RACACIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Toolchains and vendored libraries (SDL2, glslang, Vulkan headers, zlib) are
# shared with RACiT: they stay in rac-acit/tools and are never copied or moved.
# Only the runtime (tools/ps3recomp) is this port's own. A folder that exists
# under this repository's tools/ wins over the shared one.
get_filename_component(_shared "${RACACIT_ROOT}/../rac-acit/tools" ABSOLUTE)
set(NEXUS_SHARED_TOOLS "${_shared}" CACHE PATH "Shared toolchain folder (rac-acit/tools)")
function(nexus_tool out name)
    if(EXISTS "${RACACIT_ROOT}/tools/${name}")
        set(${out} "${RACACIT_ROOT}/tools/${name}" PARENT_SCOPE)
    else()
        set(${out} "${NEXUS_SHARED_TOOLS}/${name}" PARENT_SCOPE)
    endif()
endfunction()
nexus_tool(NEXUS_SDL2_DIR    sdl2-win)
nexus_tool(NEXUS_GLSLANG_DIR glslang-src)
nexus_tool(NEXUS_VKHDR_DIR   Vulkan-Headers)
nexus_tool(NEXUS_ZLIB_DIR    zlib)
set(NEXUS_ZLIB_DIR "${NEXUS_ZLIB_DIR}" CACHE PATH "" FORCE)

# zig cc keeps a frame pointer in every function by default, a register the lifted
# code could use; and on this target clang assumes math calls may set errno, so sqrt()
# stayed a real call (to zig's software square root) even with AVX2 on. Neither changes
# a result: x86's square root is correctly rounded, as the software one was.
if(NOT MSVC)
    add_compile_options(-fomit-frame-pointer -fno-math-errno)
endif()

# ---- SDL2 (prebuilt by scripts/build_windows.sh into tools/sdl2-win) -------
list(APPEND CMAKE_PREFIX_PATH "${NEXUS_SDL2_DIR}")
find_package(SDL2 REQUIRED CONFIG)

# ---- glslang (vendored): HLSL -> SPIR-V ------------------------------------
set(ENABLE_OPT              OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL             ON  CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS           OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL  OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL          OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS       OFF CACHE BOOL "" FORCE)
add_subdirectory("${NEXUS_GLSLANG_DIR}" "${CMAKE_BINARY_DIR}/glslang" EXCLUDE_FROM_ALL)
foreach(t glslang SPIRV glslang-default-resource-limits)
    if(TARGET ${t} AND NOT TARGET glslang::${t})
        add_library(glslang::${t} ALIAS ${t})
    endif()
endforeach()

# ---- the game ----------------------------------------------------------------
set(PS3RECOMP_RSX_VULKAN   ON  CACHE BOOL "" FORCE)
set(PS3RECOMP_WIN_USE_SDL2 ON  CACHE BOOL "" FORCE)
set(PS3RECOMP_BUILD_TESTS  OFF CACHE BOOL "" FORCE)
set(PS3RECOMP_DIR "${RACACIT_ROOT}/tools/ps3recomp")
# NEXUS_RECOMP_DIR: another lift for a test build (ppu_regs.py --poison).
set(NEXUS_RECOMP_DIR "${RACACIT_ROOT}/game/src/recomp" CACHE PATH "Folder of the lifted PPU code")
set(RECOMP_DIR "${NEXUS_RECOMP_DIR}" CACHE PATH "" FORCE)
set(SPU_DIR    "${RACACIT_ROOT}/game/spu"        CACHE PATH "" FORCE)
set(PS3RECOMP_VULKAN_INCLUDE_DIR "${NEXUS_VKHDR_DIR}/include" CACHE PATH "" FORCE)

# ---- profile-guided build --------------------------
# NEXUS_PGO_GEN=ON: a training build. It counts how often each block runs and writes the counts to
# NEXUS_PGO_FILE (game/pgo_rt.c); scripts/dev/pgo_merge.py makes the profile from them.
# NEXUS_PGO_PROFILE: the profile the normal build is laid out by. It holds function names, block
# hashes and counts only. A function whose code changed since is built without it. pgso off: code the
# training runs never reached is still built for speed.
# NEXUS_PGO_FE=ON with it: counters placed by the C front end. Their profile is tied to the source, not to one
# compiler's blocks, so it also fits the arm64 build, "Speed work").
option(NEXUS_PGO_GEN "Training build: count the blocks that run" OFF)
option(NEXUS_PGO_FE "Training build: a profile for the Android build" OFF)
set(_prof "")
if(EXISTS "${RACACIT_ROOT}/game/pgo/nexus.profdata")
    set(_prof "${RACACIT_ROOT}/game/pgo/nexus.profdata")
endif()
set(NEXUS_PGO_PROFILE "${_prof}" CACHE FILEPATH "Profile for the build (empty: none)")
if(NOT MSVC AND NEXUS_PGO_GEN AND NEXUS_PGO_FE)
    add_compile_options(-fprofile-instr-generate)
elseif(NOT MSVC AND NEXUS_PGO_GEN)
    add_compile_options(-fprofile-generate "SHELL:-mllvm -disable-vp=true")
elseif(NOT MSVC AND NEXUS_PGO_PROFILE)
    add_compile_options("-fprofile-use=${NEXUS_PGO_PROFILE}" "SHELL:-mllvm -pgso=false"
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date)
    # The profile is no file ninja knows of: its hash on the command line rebuilds what depends on it.
    file(MD5 "${NEXUS_PGO_PROFILE}" _prof_id)
    add_compile_definitions(NEXUS_PGO_ID=${_prof_id})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NEXUS_PGO_PROFILE}")
endif()
add_subdirectory("${RACACIT_ROOT}/game" "${CMAKE_BINARY_DIR}/game")
if(NEXUS_PGO_GEN)
    target_sources(NexusRecomp PRIVATE "${RACACIT_ROOT}/game/pgo_rt.c")
    set_source_files_properties("${RACACIT_ROOT}/game/pgo_rt.c" TARGET_DIRECTORY NexusRecomp PROPERTIES COMPILE_OPTIONS "-fno-profile-generate;-fno-profile-instr-generate")
endif()
