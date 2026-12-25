cmake_minimum_required(VERSION 3.21)
project(winlose13 VERSION 1.0 LANGUAGES C)

# Build:    cmake -S . -B build && cmake --build build --parallel
# Run:      session/winlose-session        (uses ./build)
# Install:  cmake --install build --prefix /usr/local

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)
include(FetchContent)

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
    wayland-client wayland-egl wayland-cursor egl glesv2 xkbcommon libwebp libwebpdemux freetype2 fontconfig harfbuzz
    librsvg-2.0 cairo
    xkbcommon-x11 x11 x11-xcb xcb xrandr xext xtst) # X11 and Wayland backends are both built in
pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
find_program(RSVG_CONVERT rsvg-convert REQUIRED)   # librsvg2-bin
find_program(CWEBP cwebp)                          # webp encoder (optional)
find_program(FFMPEG ffmpeg)                       # webp encoder fallback

# ---------------------------------------------------------------- raylib

# Only the drawing part of raylib, on OpenGL ES 2; windows and input come from
# src/wl.c, so GLFW is not used. raylib's own CMake cannot combine its "Memory"
# platform with GLES, so the four source files are compiled here.
# Offline build: -DFETCHCONTENT_SOURCE_DIR_RAYLIB=/path/to/raylib-6.2
FetchContent_Declare(raylib
    GIT_REPOSITORY https://github.com/raysan5/raylib.git
    GIT_TAG 6.2
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-configure) # download only
FetchContent_MakeAvailable(raylib)

set(RL ${raylib_SOURCE_DIR}/src)
add_library(raylib_gles STATIC ${RL}/rcore.c ${RL}/rshapes.c ${RL}/rtextures.c ${RL}/rtext.c)
set_target_properties(raylib_gles PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_definitions(raylib_gles PRIVATE
    PLATFORM_MEMORY GRAPHICS_API_OPENGL_ES2 SUPPORT_FILEFORMAT_JPG=1 _GNU_SOURCE)
target_compile_options(raylib_gles PRIVATE -fno-strict-aliasing)
target_include_directories(raylib_gles SYSTEM PUBLIC ${RL})
target_link_libraries(raylib_gles PUBLIC PkgConfig::DEPS m ${CMAKE_DL_LIBS} pthread rt)

# ---------------------------------------------------------------- Clay

# Single-header UI layout library; src/layout.c compiles it. Pinned to a commit
# because the last release (0.14) lacks later layout and scrolling fixes.
# Offline build: -DFETCHCONTENT_SOURCE_DIR_CLAY=/path/to/clay
FetchContent_Declare(clay
    GIT_REPOSITORY https://github.com/nicbarker/clay.git
    GIT_TAG e6cc36941ab2af5d81107617039d6f527a1c660b
    SOURCE_SUBDIR do-not-configure) # header only
FetchContent_MakeAvailable(clay)

# ---------------------------------------------------------------- protocols

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
set(PROTOCOL_SOURCES)
foreach(name IN ITEMS xdg-shell xdg-decoration-unstable-v1 wlr-layer-shell-unstable-v1
        wlr-foreign-toplevel-management-unstable-v1 virtual-keyboard-unstable-v1
        wlr-data-control-unstable-v1 text-input-unstable-v3)
    set(xml ${CMAKE_CURRENT_SOURCE_DIR}/protocols/${name}.xml)
    set(header ${GEN}/${name}-client-protocol.h)
    set(code ${GEN}/${name}-protocol.c)
    add_custom_command(OUTPUT ${header} ${code}
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header}
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml}
        COMMENT "Protocol ${name}"
        VERBATIM)
    list(APPEND PROTOCOL_SOURCES ${header} ${code})
endforeach()

# ---------------------------------------------------------------- programs

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin)
add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
    -Wno-format-truncation)

add_library(winlose_core STATIC
    src/wl.c src/x11.c src/backend.c src/util.c src/gfx.c src/font.c src/icons.c src/config.c src/pins.c src/recent.c src/ui.c src/layout.c
    src/apps.c src/sys.c src/audio.c src/match.c src/unicode.c src/i18n.c src/format.c src/ime.c src/csd.c src/thumbs.c src/fileclip.c src/mimetypes.c
    ${PROTOCOL_SOURCES})
target_include_directories(winlose_core PUBLIC src ${GEN})
target_include_directories(winlose_core SYSTEM PUBLIC ${clay_SOURCE_DIR})
target_link_libraries(winlose_core PUBLIC raylib_gles)

file(GLOB shell_sources CONFIGURE_DEPENDS src/shell/*.c)
add_executable(winlose-shell ${shell_sources})
target_link_libraries(winlose-shell PRIVATE winlose_core PkgConfig::DBUS)

file(GLOB app_sources CONFIGURE_DEPENDS src/apps/*.c)
add_executable(winlose-app ${app_sources})
target_link_libraries(winlose-app PRIVATE winlose_core)

# ---------------------------------------------------------------- assets

# build/assets mirrors the installed layout, so the programs run from the build tree.
set(ASSETS ${CMAKE_CURRENT_BINARY_DIR}/assets)
file(MAKE_DIRECTORY ${ASSETS}/icons/webp/glyphs ${ASSETS}/icons/webp/apps)
foreach(dir IN ITEMS fonts wallpapers icons/apps i18n)
    file(CREATE_LINK ${CMAKE_CURRENT_SOURCE_DIR}/assets/${dir} ${ASSETS}/${dir} SYMBOLIC)
endforeach()

# SVG -> lossless WebP, at the size each kind is drawn from.
set(icons)
foreach(kind IN ITEMS glyphs apps)
    file(GLOB svgs CONFIGURE_DEPENDS assets/icons/${kind}/*.svg)
    foreach(svg IN LISTS svgs)
        get_filename_component(name ${svg} NAME_WE)
        set(out ${ASSETS}/icons/webp/${kind}/${name}.webp)
        add_custom_command(OUTPUT ${out}
            COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSVG=${svg} -DOUT=${out}
                    -DRSVG_CONVERT=${RSVG_CONVERT} -DCWEBP=${CWEBP} -DFFMPEG=${FFMPEG}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/icon.cmake
            DEPENDS ${svg} cmake/icon.cmake
            COMMENT "Icon ${kind}/${name}"
            VERBATIM)
        list(APPEND icons ${out})
    endforeach()
endforeach()
add_custom_target(icons ALL DEPENDS ${icons})

# ---------------------------------------------------------------- Windows fonts

# Segoe UI Variable and Segoe Fluent Icons are Microsoft's and are not bundled.
# `cmake --build build --target fonts` downloads them from Microsoft into your
# font folder after showing their licence; -DWINLOSE_ACCEPT_MS_EULA=ON accepts
# it and fetches them as part of the build.
option(WINLOSE_ACCEPT_MS_EULA "Accept Microsoft's font licence and download the Segoe fonts while building" OFF)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(FETCH_FONTS ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/session/bin/winlose-fonts)
if(WINLOSE_ACCEPT_MS_EULA)
    add_custom_target(fonts ALL COMMAND ${FETCH_FONTS} --accept-eula VERBATIM)
else()
    add_custom_target(fonts COMMAND ${FETCH_FONTS} USES_TERMINAL VERBATIM)
    message(STATUS "Windows fonts: build the 'fonts' target (or run winlose-fonts) to download them")
endif()

# ---------------------------------------------------------------- install

set(SHARE ${CMAKE_INSTALL_DATADIR}/winlose13)
install(TARGETS winlose-shell winlose-app)
install(PROGRAMS session/winlose-session session/winlose-session-x11 session/bin/winlose-terminal session/bin/winlose-screenshot
    session/bin/winlose-fonts session/bin/winlose-phone session/bin/winlose-uninstall session/bin/winlose-filechooser
    session/bin/winlose-session-env
    DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY assets/fonts assets/wallpapers assets/i18n DESTINATION ${SHARE}/assets)
install(DIRECTORY assets/icons/apps ${ASSETS}/icons/webp DESTINATION ${SHARE}/assets/icons)
install(DIRECTORY session/labwc session/cursors session/xdg-desktop-portal DESTINATION ${SHARE})
install(FILES session/xdg-desktop-portal/winlose13-portals.conf DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal)
install(DIRECTORY session/applications/ DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    FILES_MATCHING PATTERN "*.desktop")
install(FILES session/winlose13.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/wayland-sessions)
file(GLOB WINLOSE_XSESSIONS session/xsessions/*.desktop)
install(FILES ${WINLOSE_XSESSIONS} DESTINATION ${CMAKE_INSTALL_DATADIR}/xsessions)
