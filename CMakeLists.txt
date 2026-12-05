cmake_minimum_required(VERSION 3.20)
project(huesync-qt VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
include(GNUInstallDirs)
find_package(Qt6 REQUIRED COMPONENTS Core Network DBus)
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(WP /usr/share/wayland-protocols/staging)

# Wayland protocol glue, generated at build time
set(PROTOS
    ext-image-capture-source/ext-image-capture-source-v1
    ext-image-copy-capture/ext-image-copy-capture-v1
    ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1)
set(PROTO_SRCS)
foreach(p ${PROTOS})
    get_filename_component(n ${p} NAME)
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/${n}-client-protocol.h ${CMAKE_BINARY_DIR}/${n}-protocol.c
        COMMAND ${WAYLAND_SCANNER} client-header ${WP}/${p}.xml ${CMAKE_BINARY_DIR}/${n}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code ${WP}/${p}.xml ${CMAKE_BINARY_DIR}/${n}-protocol.c
        DEPENDS ${WP}/${p}.xml)
    list(APPEND PROTO_SRCS ${CMAKE_BINARY_DIR}/${n}-protocol.c ${CMAKE_BINARY_DIR}/${n}-client-protocol.h)
endforeach()

add_library(huesync_core STATIC
    src/config.cpp src/hue/hueclient.cpp src/hue/streamer.cpp
    src/capture/wlcapture.cpp src/daemon/engine.cpp src/daemon/mediawatch.cpp ${PROTO_SRCS})
target_include_directories(huesync_core PUBLIC src ${CMAKE_BINARY_DIR} ${WAYLAND_CLIENT_INCLUDE_DIRS})
target_link_libraries(huesync_core PUBLIC Qt6::Core Qt6::Network Qt6::DBus ${WAYLAND_CLIENT_LIBRARIES})

add_executable(huesyncd src/daemon/main.cpp src/daemon/dbus.h)
target_link_libraries(huesyncd PRIVATE huesync_core)
install(TARGETS huesyncd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(model-test tests/model-test.cpp)
enable_testing()
add_test(NAME model-equivalence COMMAND model-test)

# ---- settings window (shared by the panel plugin and the stand-alone program)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_library(huesync_ui STATIC ui/settingswidget.cpp ui/settingswidget.h ui/lampmap.cpp ui/lampmap.h ui/daemonclient.h)
target_include_directories(huesync_ui PUBLIC ui src)
target_link_libraries(huesync_ui PUBLIC Qt6::Widgets Qt6::DBus Qt6::Network)
set_target_properties(huesync_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(huesync-settings ui/settings-main.cpp)
target_link_libraries(huesync-settings PRIVATE huesync_ui)
install(TARGETS huesync-settings RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/huesync-settings.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

# ---- LXQt panel plugin (needs lxqt-panel's installed headers in /usr/include/lxqt)
add_library(huesync MODULE plugin/huesyncplugin.cpp plugin/huesyncplugin.h)
target_include_directories(huesync PRIVATE /usr/include)
target_link_libraries(huesync PRIVATE huesync_ui)
# symbols of the panel (ILXQtPanel etc.) are resolved from the lxqt-panel executable at load time
set_target_properties(huesync PROPERTIES PREFIX "lib")
install(TARGETS huesync LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/lxqt-panel)
install(FILES data/huesync.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/lxqt/lxqt-panel)
install(FILES data/org.huesync.Daemon.service DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services)

# development aid, not installed: draws the lamp map with made-up data
add_executable(lampmap-demo tools/lampmap-demo.cpp)
target_link_libraries(lampmap-demo PRIVATE huesync_ui)
