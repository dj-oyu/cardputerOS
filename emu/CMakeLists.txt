# CardputerOS emulator bridge (host side).
#   czemu        static library: shared RAM, PV services, QEMU supervision
#   czhelper     headless helper (net/WiFi/BT services, attach or launch mode)
#   czbridge     plugin for the CardputerZero emulator (libczbridge.dylib)
# Build: emu/build.sh  (or: cmake -S emu -B emu/build && cmake --build emu/build)
cmake_minimum_required(VERSION 3.16)
project(czemu C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

get_filename_component(CZ_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(CZ_EMULATOR_DIR ${CZ_ROOT}/tools/cache/emulator CACHE PATH
    "CardputerZero emulator source tree (LVGL headers + lv_conf.h for the plugin)")

add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SLIRP IMPORTED_TARGET slirp)
pkg_check_modules(SDL2 IMPORTED_TARGET sdl2)
find_package(Threads REQUIRED)
find_package(ZLIB)

# ---- core ------------------------------------------------------------------
add_library(czemu STATIC
    core/czemu.c core/net_slirp.c core/wifi_sim.c core/bt_service.c core/sensors.c core/ir.c)
target_include_directories(czemu PUBLIC include ${CZ_ROOT}/include)
target_link_libraries(czemu PUBLIC Threads::Threads)
if(NOT APPLE)
    target_link_libraries(czemu PUBLIC m)
endif()
if(SLIRP_FOUND)
    target_compile_definitions(czemu PRIVATE CZEMU_HAVE_SLIRP=1)
    target_link_libraries(czemu PUBLIC PkgConfig::SLIRP)
else()
    message(WARNING "libslirp not found (brew install libslirp): networking disabled")
endif()

# Bluetooth controller simulator from the bt agent (emu/sim/bt), if present.
file(GLOB CZ_BT_SIM_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sim/bt/*.c ${CMAKE_CURRENT_SOURCE_DIR}/sim/bt/*.h)
list(FILTER CZ_BT_SIM_SRC INCLUDE REGEX ".*\\.c$")
list(FILTER CZ_BT_SIM_SRC EXCLUDE REGEX ".*/(test|main)[^/]*\\.c$")
if(CZ_BT_SIM_SRC AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sim/bt/bt_sim.h AND NOT CZ_NO_BT_SIM)
    message(STATUS "bt: using controller simulator emu/sim/bt")
    # the headphones' AAC decoder is the player's
    target_sources(czemu PRIVATE ${CZ_BT_SIM_SRC} ${CZ_ROOT}/lib/codecs/aac.c ${CZ_ROOT}/lib/codecs/aac_tables.c)
    target_include_directories(czemu PRIVATE ${CZ_ROOT}/third_party/minimp3)
    target_include_directories(czemu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sim/bt)
    target_compile_definitions(czemu PRIVATE CZEMU_HAVE_BT_SIM=1)
else()
    message(STATUS "bt: emu/sim/bt not available, stub controller")
endif()

# ---- headless helper -------------------------------------------------------
add_executable(czhelper helper/czhelper.c)
target_link_libraries(czhelper PRIVATE czemu)

# ---- emulator plugin -------------------------------------------------------
set(LVGL_INC ${CZ_EMULATOR_DIR}/lib)
if(EXISTS ${LVGL_INC}/lvgl/lvgl.h AND EXISTS ${CZ_EMULATOR_DIR}/lv_conf.h AND SDL2_FOUND)
    add_library(czbridge SHARED plugin/czbridge.c plugin/keymap.c)
    target_include_directories(czbridge PRIVATE
        plugin ${LVGL_INC} ${CZ_EMULATOR_DIR} ${SDL2_INCLUDE_DIRS})
    # <SDL2/SDL.h>: parent of the sdl2 include dir
    foreach(_d ${SDL2_INCLUDE_DIRS})
        get_filename_component(_p ${_d} DIRECTORY)
        target_include_directories(czbridge PRIVATE ${_p})
    endforeach()
    target_compile_definitions(czbridge PRIVATE LV_CONF_INCLUDE_SIMPLE=1)
    target_compile_options(czbridge PRIVATE -fvisibility=hidden)
    target_link_libraries(czbridge PRIVATE czemu)
    if(ZLIB_FOUND)
        target_link_libraries(czbridge PRIVATE ZLIB::ZLIB)
    else()
        target_link_libraries(czbridge PRIVATE z)
    endif()
    # LVGL + SDL come from the emulator executable at dlopen time
    if(APPLE)
        target_link_options(czbridge PRIVATE -undefined dynamic_lookup)
    else()
        target_link_options(czbridge PRIVATE -Wl,--unresolved-symbols=ignore-all)
    endif()
    set_target_properties(czbridge PROPERTIES PREFIX "lib" OUTPUT_NAME czbridge)
else()
    message(WARNING "plugin not built: need ${LVGL_INC}/lvgl/lvgl.h, ${CZ_EMULATOR_DIR}/lv_conf.h "
                    "(run emu/build.sh to fetch the emulator) and SDL2 headers")
endif()

# ---- host unit tests (tests/host/emu) ---------------------------------------
add_executable(czemu_unit_tests EXCLUDE_FROM_ALL
    ${CZ_ROOT}/tests/host/emu/test_core.c plugin/keymap.c)
target_include_directories(czemu_unit_tests PRIVATE plugin ${SDL2_INCLUDE_DIRS})
foreach(_d ${SDL2_INCLUDE_DIRS})
    get_filename_component(_p ${_d} DIRECTORY)
    target_include_directories(czemu_unit_tests PRIVATE ${_p})
endforeach()
target_link_libraries(czemu_unit_tests PRIVATE czemu)
