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
