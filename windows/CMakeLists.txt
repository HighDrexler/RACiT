# Windows build (personal use): the same game project as Linux/Android, with
# SDL2 for window/input/audio and the Vulkan RSX backend. Cross-compiled from
# Linux with tools/zig-win/toolchain.cmake, or built natively with clang.
cmake_minimum_required(VERSION 3.22)
project(racacit_windows C CXX)

get_filename_component(RACACIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# zig cc keeps a frame pointer in every function by default, a register the lifted
# code could use; and on this target clang assumes math calls may set errno, so sqrt()
# stayed a real call (to zig's software square root) even with AVX2 on. Neither changes
# a result: x86's square root is correctly rounded, as the software one was.
if(NOT MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fomit-frame-pointer;-fno-math-errno>")
endif()

# ---- SDL2 (prebuilt by scripts/build_windows.sh into tools/sdl2-win) -------
list(APPEND CMAKE_PREFIX_PATH "${RACACIT_ROOT}/tools/sdl2-win")
find_package(SDL2 REQUIRED CONFIG)

# ---- glslang (vendored): HLSL -> SPIR-V ------------------------------------
set(ENABLE_OPT              OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL             ON  CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS           OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL  OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL          OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS       OFF CACHE BOOL "" FORCE)
add_subdirectory("${RACACIT_ROOT}/tools/glslang-src" "${CMAKE_BINARY_DIR}/glslang" EXCLUDE_FROM_ALL)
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
set(RACACIT_GAME_PROFILE "" CACHE STRING "Game profile used by the generated lift")
if(RACACIT_GAME_PROFILE STREQUAL "BCUS98124-1.20")
    set(_generated "${RACACIT_ROOT}/out/${RACACIT_GAME_PROFILE}")
    set(_ppu "${_generated}/recomp")
    set(_host "${_generated}/host")
else()
    set(_generated "${RACACIT_ROOT}/game")
    set(_ppu "${_generated}/src/recomp")
    set(_host "${_generated}")
endif()
set(RECOMP_DIR "${_ppu}"           CACHE PATH "Lifted PPU sources")
set(SPU_DIR    "${_generated}/spu" CACHE PATH "Lifted SPU sources")
set(PRX_DIR    "${_generated}/prx" CACHE PATH "Firmware-derived PPU sources")
set(HOST_DIR   "${_host}"          CACHE PATH "Version-selected host sources")
set(PS3RECOMP_VULKAN_INCLUDE_DIR "${RACACIT_ROOT}/tools/Vulkan-Headers/include" CACHE PATH "" FORCE)

# ---- profile-guided build ---------------------------------------------------
# RACACIT_PGO_GEN=ON: a training build. It counts how often each block runs and writes the counts to
# RACACIT_PGO_FILE (game/pgo_rt.c); they are merged into a .profdata afterwards.
# RACACIT_PGO_PROFILE: the profile a normal build is laid out by. It holds function names, block hashes and
# counts only. A function whose code changed since is built without it. pgso off: code the training runs
# never reached is still built for speed.
option(RACACIT_PGO_GEN "Training build: count the blocks that run" OFF)
set(RACACIT_PGO_PROFILE "" CACHE FILEPATH "Profile for the build (empty: none)")
if(NOT MSVC AND RACACIT_PGO_GEN)
    add_compile_options(-fprofile-generate "SHELL:-mllvm -disable-vp=true")
elseif(NOT MSVC AND RACACIT_PGO_PROFILE)
    add_compile_options("-fprofile-use=${RACACIT_PGO_PROFILE}" "SHELL:-mllvm -pgso=false"
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin)
    # The profile is no file ninja knows of: its hash on the command line rebuilds what depends on it.
    file(MD5 "${RACACIT_PGO_PROFILE}" _prof_id)
    add_compile_definitions(RACACIT_PGO_ID=${_prof_id})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RACACIT_PGO_PROFILE}")
endif()
add_subdirectory("${RACACIT_ROOT}/game" "${CMAKE_BINARY_DIR}/game")
if(RACACIT_PGO_GEN)
    target_sources(RaCACiTRecomp PRIVATE "${RACACIT_ROOT}/game/pgo_rt.c")
    set_source_files_properties("${RACACIT_ROOT}/game/pgo_rt.c" TARGET_DIRECTORY RaCACiTRecomp
        PROPERTIES COMPILE_OPTIONS "-fno-profile-generate")
endif()
