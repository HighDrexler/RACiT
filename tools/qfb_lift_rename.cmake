# qfb_lift_rename.cmake (2026-12-14) -- rename lifted definitions wherever the lifter put them.
#
#   qfb_lift_renames(<sources list var> <func address> ...)      e.g. qfb_lift_renames(RECOMP_SOURCES 005DA3F0 00481B60)
#
# Each `void func_<addr>(ppu_context* ctx) {` becomes func_<addr>_lifted (tod_lift_rename, tools/combat_log_ppu_patch.cmake):
# the port provides func_<addr> itself and calls the lifted one. Which chunk file holds a function depends on the lift
# (a re-lift moves them), so the chunks are searched here; a chunk with several renames is renamed one after another,
# and its final copy (gen/qfb_rename<k>/<chunk>) replaces it in the list. A function that is in no chunk stops CMake.
include("${CMAKE_CURRENT_LIST_DIR}/combat_log_ppu_patch.cmake")   # tod_lift_rename()

function(qfb_lift_renames srcvar)
    set(addrs ${ARGN})
    string(REPLACE ";" "|" alt "${addrs}")
    set(out_list "")
    set(found "")
    foreach(src IN LISTS ${srcvar})
        set(cur "${src}")
        if(src MATCHES "ppu_recomp_[0-9]+\\.cpp$")
            file(STRINGS "${src}" defs REGEX "^void func_(${alt})\\(ppu_context\\* ctx\\) \\{$")
            get_filename_component(name "${src}" NAME)
            set(k 0)
            foreach(d IN LISTS defs)
                string(REGEX REPLACE "^void func_([0-9A-Fa-f]+)\\(.*$" "\\1" a "${d}")
                list(APPEND found "${a}")
                math(EXPR k "${k} + 1")
                tod_lift_rename("${cur}" "${CMAKE_BINARY_DIR}/gen/qfb_rename${k}/${name}" "${a}" renamed)
                set(cur "${renamed}")
                message(STATUS "Lifted rename:   func_${a} in ${name}")
            endforeach()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
        endif()
        list(APPEND out_list "${cur}")
    endforeach()
    foreach(a IN LISTS addrs)
        if(NOT a IN_LIST found)
            message(FATAL_ERROR "qfb_lift_renames: no lifted definition of func_${a} in ${srcvar}")
        endif()
    endforeach()
    set(${srcvar} "${out_list}" PARENT_SCOPE)
endfunction()
