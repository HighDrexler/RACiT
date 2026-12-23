# libracit_gpu.so + libadrenotools' hook libraries (libhook_impl.so, libmain_hook.so) for app/src/main/jniLibs/arm64-v8a.
# Built on its own with the NDK (build_gpu.cmd); static libc++ so the hooks need nothing from the APK in their namespace.
cmake_minimum_required(VERSION 3.14)
project(racit_gpu C CXX)

add_subdirectory(libadrenotools)

add_library(racit_gpu SHARED racit_gpu.c)
target_link_libraries(racit_gpu adrenotools log)
set_target_properties(racit_gpu PROPERTIES C_VISIBILITY_PRESET hidden)
target_link_options(racit_gpu PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,-z,max-page-size=16384")
foreach(t hook_impl main_hook)
  target_link_options(${t} PRIVATE "-Wl,-z,max-page-size=16384")
endforeach()
