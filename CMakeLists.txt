cmake_minimum_required(VERSION 3.25)
project(simple-video-tools VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(FetchContent)

# Release archives pinned by hash, the same files and sums as in
# packaging/aur/PKGBUILD: a moved tag cannot change what is built.
FetchContent_Declare(
  imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.0.tar.gz
  URL_HASH SHA256=42250c45df2736bcef867ae4ff404d138e5135cd36466c63143b1ea3b1c81091
)
FetchContent_Declare(
  json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
)
FetchContent_Declare(
  catch2
  URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.7.1.tar.gz
  URL_HASH SHA256=c991b247a1a0d7bb9c39aa35faf0fe9e19764213f28ffba3109388e62ee0269c
)
FetchContent_Declare(
  nfd
  URL https://github.com/btzy/nativefiledialog-extended/archive/refs/tags/v1.3.0.tar.gz
  URL_HASH SHA256=2fea19102cf4d5283a80fb87a784792166988e85bb92baa962d34f72b22dcc1a
)
# Portal-backed dialogs on Linux (xdg-desktop-portal over dbus), no GTK
# link; on Windows/macOS NFD uses the native APIs regardless.
set(NFD_PORTAL ON CACHE BOOL "" FORCE)
set(NFD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(imgui json catch2 nfd)

# Dear ImGui ships no CMakeLists; build it plus the glfw+opengl3 backends.
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
)

# Self-contained release binary: link glfw/epoxy/mpv statically from a
# prefix built by packaging/build-static-deps.sh (put its lib/pkgconfig
# first on PKG_CONFIG_PATH). Default OFF: dev and distro builds link the
# system shared libs.
option(SVT_STATIC_DEPS "Link glfw, epoxy and mpv statically" OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(glfw3 REQUIRED IMPORTED_TARGET glfw3)
pkg_check_modules(mpv REQUIRED IMPORTED_TARGET mpv)
pkg_check_modules(epoxy REQUIRED IMPORTED_TARGET epoxy)
pkg_check_modules(fontconfig REQUIRED IMPORTED_TARGET fontconfig)
find_package(OpenGL REQUIRED)

if(SVT_STATIC_DEPS)
  # _STATIC_LDFLAGS carries the full pkg-config --static link line
  # (Libs.private closure: ffmpeg libs, libass, libplacebo, ...).
  set(GLFW_DEP ${glfw3_STATIC_LDFLAGS})
  set(MPV_DEP ${mpv_STATIC_LDFLAGS})
  set(EPOXY_DEP ${epoxy_STATIC_LDFLAGS})
  target_include_directories(imgui PUBLIC ${glfw3_STATIC_INCLUDE_DIRS})
else()
  set(GLFW_DEP PkgConfig::glfw3)
  set(MPV_DEP PkgConfig::mpv)
  set(EPOXY_DEP PkgConfig::epoxy)
endif()

target_link_libraries(imgui PUBLIC ${GLFW_DEP} OpenGL::GL)

# Shared by every tool: binary lookup, subprocesses, probe, smart render.
add_library(svt_core STATIC
  core/cutter.cpp
  core/paths.cpp
  core/subprocess.cpp
)
target_include_directories(svt_core PUBLIC core)
target_link_libraries(svt_core PUBLIC nlohmann_json::nlohmann_json)
target_compile_options(svt_core PRIVATE -Wall -Wextra)

# The fonts, the window and the mpv video view. multicam uses all of
# it; the trimmer takes the fonts and still carries its own copy of the
# rest in trimmer/main.cpp.
add_library(svt_ui STATIC
  ui/fonts.cpp
  ui/mpv_view.cpp
  ui/window.cpp
)
target_include_directories(svt_ui PUBLIC ui)
target_link_libraries(svt_ui PUBLIC imgui ${MPV_DEP} ${EPOXY_DEP}
                      PkgConfig::fontconfig)
if(SVT_STATIC_DEPS)
  target_include_directories(svt_ui PUBLIC ${mpv_STATIC_INCLUDE_DIRS}
                             ${epoxy_STATIC_INCLUDE_DIRS})
endif()
target_compile_definitions(svt_ui PUBLIC GLFW_INCLUDE_NONE)
target_compile_options(svt_ui PRIVATE -Wall -Wextra)

# The trimmer's UI-free logic; shared by the app and tests.
add_library(trimmer_core STATIC
  trimmer/model.cpp
  trimmer/waveform.cpp
)
target_include_directories(trimmer_core PUBLIC trimmer)
target_link_libraries(trimmer_core PUBLIC svt_core)
target_compile_options(trimmer_core PRIVATE -Wall -Wextra)

add_executable(trimmer
  trimmer/main.cpp
  trimmer/timeline.cpp
)
target_link_libraries(trimmer PRIVATE trimmer_core svt_ui imgui nfd ${MPV_DEP}
                      ${EPOXY_DEP})
if(SVT_STATIC_DEPS)
  target_include_directories(trimmer PRIVATE ${mpv_STATIC_INCLUDE_DIRS}
                             ${epoxy_STATIC_INCLUDE_DIRS})
endif()
target_compile_definitions(trimmer PRIVATE GLFW_INCLUDE_NONE)
target_compile_options(trimmer PRIVATE -Wall -Wextra)

# Multicam's UI-free logic (sync, mapping, project file) and its CLI.
add_library(multicam_core STATIC
  multicam/edit.cpp
  multicam/export.cpp
  multicam/look.cpp
  multicam/project.cpp
  multicam/proxy.cpp
  multicam/session.cpp
  multicam/sync.cpp
)
target_include_directories(multicam_core PUBLIC multicam)
target_link_libraries(multicam_core PUBLIC svt_core)
target_compile_options(multicam_core PRIVATE -Wall -Wextra)

add_executable(multicam
  multicam/app.cpp
  multicam/launcher.cpp
  multicam/main.cpp
)
target_link_libraries(multicam PRIVATE multicam_core svt_ui nfd)
target_compile_options(multicam PRIVATE -Wall -Wextra)

include(GNUInstallDirs)
install(TARGETS trimmer multicam RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
foreach(app trimmer multicam)
  install(FILES packaging/${app}.desktop
          DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  foreach(size 16 32 48 64 128 256)
    install(FILES packaging/icons/${app}-${size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
            RENAME ${app}.png)
  endforeach()
endforeach()
install(FILES packaging/icons/multicam.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

enable_testing()
add_executable(trimmer_tests
  tests/test_core.cpp
  tests/test_job.cpp
  tests/test_cutter.cpp
  tests/test_model.cpp
  tests/test_waveform.cpp
)
target_link_libraries(trimmer_tests PRIVATE trimmer_core Catch2::Catch2WithMain)
target_compile_options(trimmer_tests PRIVATE -Wall -Wextra)
add_test(NAME trimmer_tests COMMAND trimmer_tests)

# Multicam: pure logic, plus sync and the preview grid against real
# ffmpeg and mpv (those cases skip when the binaries are missing).
add_executable(multicam_tests
  tests/test_multicam_edit.cpp
  tests/test_multicam_export.cpp
  tests/test_multicam_look.cpp
  tests/test_multicam_project.cpp
  tests/test_multicam_proxy.cpp
  tests/test_multicam_session.cpp
  tests/test_multicam_sync.cpp
)
target_link_libraries(multicam_tests PRIVATE multicam_core
                      Catch2::Catch2WithMain)
target_compile_options(multicam_tests PRIVATE -Wall -Wextra)
add_test(NAME multicam_tests COMMAND multicam_tests)
set_tests_properties(multicam_tests PROPERTIES TIMEOUT 600)

# End-to-end export check against the real ffmpeg: generated clips go
# through probe/scan/export and every output frame is compared by hash
# with the source frame it must be. Skips (exit 77) when ffmpeg or its
# x264/x265 encoders are missing.
add_executable(trimmer_e2e tests/e2e_export.cpp)
target_link_libraries(trimmer_e2e PRIVATE trimmer_core)
target_compile_options(trimmer_e2e PRIVATE -Wall -Wextra)
add_test(NAME export_e2e
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.sh
                 $<TARGET_FILE:trimmer_e2e> ${CMAKE_CURRENT_BINARY_DIR}/e2e)
set_tests_properties(export_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
