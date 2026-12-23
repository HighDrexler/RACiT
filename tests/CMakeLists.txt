# Tests that need no game data: cmake -S tests -B build/tests && cmake --build build/tests
# && ctest --test-dir build/tests --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(racit_tests CXX)
enable_testing()
add_executable(desktop_mouse_test desktop_mouse_test.cpp ../game/desktop_mouse.cpp)
target_compile_features(desktop_mouse_test PRIVATE cxx_std_11)
find_package(Threads REQUIRED)
target_link_libraries(desktop_mouse_test PRIVATE Threads::Threads)
add_test(NAME desktop_mouse COMMAND desktop_mouse_test)
add_executable(game_data_check_test game_data_check_test.cpp ../game/game_data_check.cpp)
target_compile_features(game_data_check_test PRIVATE cxx_std_17)
add_test(NAME game_data_check COMMAND game_data_check_test)
# LunaSDK's loader API; the interpreter takes ppu_vmx.h from the runtime (scripts/setup_windows.sh fetches it).
set(RACIT_PPU_INC ${CMAKE_CURRENT_SOURCE_DIR}/../tools/ps3recomp/runtime/ppu)
if(WIN32 AND EXISTS ${RACIT_PPU_INC}/ppu_vmx.h)
    add_executable(luna_compat_test luna_compat_test.cpp ../game/luna_compat.cpp ../game/luna_sprx.cpp
        ../game/luna_prx.cpp ../game/luna_ppu.cpp)
    target_include_directories(luna_compat_test PRIVATE ../game ${RACIT_PPU_INC})
    target_compile_features(luna_compat_test PRIVATE cxx_std_20)
    add_test(NAME luna_compat COMMAND luna_compat_test)
endif()
