cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(PROJECT_VER "0.3.0")
project(espdomo)

# Bluetooth Mesh: some bulbs (Sengled) say "static OOB available" without
# needing it. ESP-IDF then insists on static OOB even when the hub has no
# value, and joining fails with "confirmation failed". Build a copy of the
# library file that falls back to No OOB when no static value is set.
idf_build_get_property(_bt_comps BUILD_COMPONENTS)
if("bt" IN_LIST _bt_comps)
    idf_component_get_property(_bt_lib bt COMPONENT_LIB)
    set(_pv_src "$ENV{IDF_PATH}/components/bt/esp_ble_mesh/core/prov_pvnr.c")
    set(_pv_dst "${CMAKE_BINARY_DIR}/patched/prov_pvnr.c")
    file(READ "${_pv_src}" _pv)
    set(_pv_old "if (oob_type & BIT(PROV_STATIC_OOB_AVAILABLE)) {")
    set(_pv_new "if ((oob_type & BIT(PROV_STATIC_OOB_AVAILABLE)) && bt_mesh_prov_get()->prov_static_oob_len) {")
    string(FIND "${_pv}" "${_pv_old}" _pv_at)
    if(_pv_at EQUAL -1)
        string(FIND "${_pv}" "${_pv_new}" _pv_done)
        if(_pv_done EQUAL -1)
            message(FATAL_ERROR "prov_pvnr.c changed upstream: update the No OOB fix in CMakeLists.txt")
        endif()
    endif()
    string(REPLACE "${_pv_old}" "${_pv_new}" _pv "${_pv}")
    file(WRITE "${_pv_dst}.tmp" "${_pv}")
    file(COPY_FILE "${_pv_dst}.tmp" "${_pv_dst}" ONLY_IF_DIFFERENT)
    set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_pv_src}")
    get_target_property(_bt_srcs ${_bt_lib} SOURCES)
    list(FIND _bt_srcs "${_pv_src}" _pv_i)
    if(_pv_i EQUAL -1)
        message(FATAL_ERROR "prov_pvnr.c not in the bt sources: update the No OOB fix in CMakeLists.txt")
    endif()
    list(REMOVE_AT _bt_srcs ${_pv_i})
    list(APPEND _bt_srcs "${_pv_dst}")
    set_property(TARGET ${_bt_lib} PROPERTY SOURCES ${_bt_srcs})
endif()

# Keep every build's ELF as elf-archive/<start of its SHA-256>.elf: the hub reports that SHA for
# its running build and for a crash, so tools/remote.py crash can name the functions later.
idf_build_get_property(_py PYTHON)
add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
    COMMAND ${_py} ${CMAKE_SOURCE_DIR}/tools/remote.py archive --quiet --elf $<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>
    VERBATIM)
