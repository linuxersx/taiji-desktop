cmake_minimum_required(VERSION 3.16)
add_compile_definitions(SDL_ENABLE_OLD_NAMES)
project(taiji_desktop VERSION 1.0.0 LANGUAGES C CXX)

set(TAIJI_BUILD_NUMBER "" CACHE STRING "Build number suffix")
if(NOT TAIJI_BUILD_NUMBER AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/BUILD_NUMBER")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/BUILD_NUMBER" TAIJI_BUILD_NUMBER)
  string(STRIP "${TAIJI_BUILD_NUMBER}" TAIJI_BUILD_NUMBER)
endif()
if(TAIJI_BUILD_NUMBER)
  set(TAIJI_VERSION "${PROJECT_VERSION}-${TAIJI_BUILD_NUMBER}")
else()
  set(TAIJI_VERSION "${PROJECT_VERSION}")
endif()
message(STATUS "Taiji version: ${TAIJI_VERSION}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED sdl3)
pkg_check_modules(PNG REQUIRED libpng)
pkg_check_modules(JPEG REQUIRED libjpeg)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)
pkg_check_modules(WEBP REQUIRED libwebp)
pkg_check_modules(GIO REQUIRED gio-2.0 glib-2.0)
pkg_check_modules(GL REQUIRED gl)
pkg_check_modules(GLES2 REQUIRED glesv2)
pkg_check_modules(EGL REQUIRED egl)
pkg_check_modules(VULKAN vulkan)
find_package(ZLIB REQUIRED)

# ── LVGL (vendored) ──────────────────────────────────────────────────────────
file(GLOB_RECURSE LVGL_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl/src/*.c"
)
list(FILTER LVGL_SOURCES EXCLUDE REGEX "[ ]2\\.c$")
add_library(lvgl STATIC ${LVGL_SOURCES})
target_include_directories(lvgl PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl/include"
  "${CMAKE_CURRENT_SOURCE_DIR}"
  ${PNG_INCLUDE_DIRS}
  ${JPEG_INCLUDE_DIRS}
  ${WEBP_INCLUDE_DIRS}
)
target_link_libraries(lvgl PUBLIC ${PNG_LIBRARIES} ${JPEG_LIBRARIES} ${WEBP_LIBRARIES} m)
target_compile_definitions(lvgl PUBLIC
  LV_CONF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h"
)
target_compile_options(lvgl PRIVATE -w)

# ── GPU presenter (LVGL framebuffer only; no 3D scene) ───────────────────────
add_library(taiji-present STATIC
  src/present/presenter_factory.cpp
  src/present/presenter_gl.cpp
  src/present/presenter_gles.cpp
  src/present/presenter_vk.cpp
  src/present/presenter_soft.cpp
)
target_include_directories(taiji-present PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/present"
  ${SDL3_INCLUDE_DIRS}
  ${GL_INCLUDE_DIRS}
  ${GLES2_INCLUDE_DIRS}
  ${EGL_INCLUDE_DIRS}
)
target_compile_definitions(taiji-present PUBLIC PRESENT_HAVE_GL=1)
if(APPLE)
  target_compile_definitions(taiji-present PUBLIC PRESENT_HAVE_GLES=0)
  find_library(COCOA_LIB Cocoa REQUIRED)
  find_library(OPENGL_LIB OpenGL REQUIRED)
  target_link_libraries(taiji-present PUBLIC ${OPENGL_LIB} ${COCOA_LIB})
else()
  target_compile_definitions(taiji-present PUBLIC PRESENT_HAVE_GLES=1)
endif()
if(VULKAN_FOUND AND NOT APPLE)
  target_compile_definitions(taiji-present PUBLIC PRESENT_HAVE_VULKAN=1)
  target_include_directories(taiji-present PUBLIC ${VULKAN_INCLUDE_DIRS})
  target_link_libraries(taiji-present PUBLIC ${VULKAN_LIBRARIES})
else()
  target_compile_definitions(taiji-present PUBLIC PRESENT_HAVE_VULKAN=0)
endif()
target_link_libraries(taiji-present PUBLIC
  ${SDL3_LIBRARIES} ${GL_LIBRARIES} ${GLES2_LIBRARIES} ${EGL_LIBRARIES} m)
target_compile_options(taiji-present PRIVATE -w)

# Shared shim: the GPU presenter bridge. Kept in a library because
# taiji-files/taiji-store also link common/backend.c.
add_library(taiji-presentshim STATIC
  src/main/present.cpp
)
target_include_directories(taiji-presentshim PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/files"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/store"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/present"
  ${SDL3_INCLUDE_DIRS}
)
target_link_libraries(taiji-presentshim PUBLIC taiji-present lvgl)

# ── Application ─────────────────────────────────────────────────────────────
add_executable(taiji
  src/main/main.c
  src/main/app.c
  src/main/lockscreen.c
  src/main/user_avatar.c
  src/main/power_lock_client.c
  src/main/screen_power.c
  src/main/apps.c
  src/main/tasks.c
  src/files/files_fs.c
  src/files/smb.c
  src/files/star_icon.c
  src/files/ui_files.c
  src/files/smb_share.c
  src/common/backend.c
  src/common/util.c
  src/common/catalog.c
  src/common/libretro.c
  src/common/config.c
  src/main/desktop.c
  src/main/desktop_watch.c
  src/main/library.c
  src/main/thumb.c
  src/main/launcher.c
  src/main/system_status.c
  src/main/system_volume.c
  src/main/audio_graph.c
  src/main/glass_backend.c
  src/main/glass_gpu.c
  src/main/system_brightness.c
  src/main/perf.c
  src/main/gpu.c
  src/main/fan.c
  src/main/network.c
  src/main/bluetooth.c
  src/main/gamepad_profile.c
  src/main/audio.c
  src/common/theme.c
  src/common/theme_auto.c
  src/common/i18n.c
  src/common/system_locale.c
  src/main/external_osk.c
  src/main/updater.c
  src/store/store.c
  src/store/store_cache.c
  src/store/ui_store.c
  src/store/icon_index.c
  src/store/appstream_index.c
  src/store/mirror.c
  src/store/backend_pacman.c
  src/store/backend_flatpak.c
  src/main/ui.c
  src/main/layout.c
  src/main/layout_game_desktop.c
  src/main/layout_home.c
  src/main/layout_home_util.c
  src/main/ui_glass_home.c
  src/main/ui_glass_backdrop.c
  src/main/ui_glass_art.c
  src/main/ui_glass_components.c
  src/main/ui_gallery.c
  src/main/ui_games.c
  src/main/ui_apps.c
  src/main/ui_control.c
  src/main/scx.c
  src/main/ui_kit.c
  src/main/ui_settings.c
  src/main/ui_settings_layout.c
  src/main/ui_modal.c
  src/main/ui_keyboard.c
  src/main/ui_gamepad.c
  src/main/ui_overview.c
  src/main/editor.c
  src/main/ui_editor.c
  src/main/oobe.c
  src/main/ui_oobe.c
)

target_include_directories(taiji PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/files"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/store"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/present"
  ${SDL3_INCLUDE_DIRS}
  ${GIO_INCLUDE_DIRS}
  ${PNG_INCLUDE_DIRS}
  ${JPEG_INCLUDE_DIRS}
  ${WEBP_INCLUDE_DIRS}
)
target_link_directories(taiji PRIVATE ${SDL3_LIBRARY_DIRS})
target_link_libraries(taiji PRIVATE
  taiji-presentshim
  taiji-present
  lvgl
  ${SDL3_LIBRARIES}
  ${PNG_LIBRARIES}
  ${SQLITE3_LIBRARIES}
  ${WEBP_LIBRARIES}
  ${GIO_LIBRARIES}
  ZLIB::ZLIB
  m
  Threads::Threads
  z
)
target_compile_definitions(taiji PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}"
)
target_compile_options(taiji PRIVATE
  -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)

add_custom_command(TARGET taiji POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:taiji>/assets"
)

install(TARGETS taiji RUNTIME DESTINATION bin)
install(DIRECTORY assets/ DESTINATION share/taiji/assets)
install(DIRECTORY assets/themes/ DESTINATION share/taiji/themes)

# ── Session helpers ──────────────────────────────────────────────────────────
# Installed under libexec so session entries and the hotkey daemon can use
# absolute paths (same layout as the old app).
install(PROGRAMS
  scripts/taiji-session-loop
  scripts/taiji-run-app
  scripts/taiji-run-background
  scripts/taiji-return
  scripts/taiji-resume
  scripts/taiji-power
  scripts/taiji-logout-picker
  scripts/taiji-tasks
  scripts/taiji-overview
  scripts/taiji-capture
  scripts/taiji-screenshot
  scripts/taiji-close-task
  scripts/taiji-task-lib
  scripts/taiji-scale
  scripts/taiji-wm
  scripts/taiji-wm-lib
  scripts/taiji-osd-fallback
  scripts/taiji-compositor-session
  scripts/taiji-compositor-supervisor
  scripts/taiji-session-recover
  scripts/taiji-overview-close
  scripts/taiji-task-open
  scripts/taiji-shot-preview
  DESTINATION libexec/taiji
)
install(PROGRAMS scripts/taiji-session DESTINATION libexec/taiji)
install(FILES packaging/x11/openbox-rc.xml DESTINATION share/taiji)
install(FILES packaging/xsessions/taiji.desktop
        DESTINATION share/xsessions RENAME taiji-x11.desktop)
install(DIRECTORY packaging/sddm/themes/taiji/
        DESTINATION share/sddm/themes/taiji)
install(FILES assets/fonts/TaijiCJK.ttf
        DESTINATION share/sddm/themes/taiji/assets)
install(FILES assets/images/splash.jpg
        DESTINATION share/sddm/themes/taiji/assets)
install(FILES packaging/taiji.desktop DESTINATION share/applications)
install(FILES assets/images/app_icon.png
        DESTINATION share/icons/hicolor/256x256/apps RENAME taiji.png)

# ── Peripheral programs ──────────────────────────────────────────────────────
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
pkg_check_modules(X11 REQUIRED x11)
pkg_check_modules(XEXT REQUIRED xext)

add_executable(taiji-osd
  src/main/osd.c
  src/protocol/wlr-layer-shell-unstable-v1-protocol.c
  src/protocol/viewporter-protocol.c
  src/protocol/fractional-scale-v1-protocol.c
  src/protocol/xdg-shell-protocol.c
  src/common/theme.c
  src/common/i18n.c
  src/common/config.c
  src/common/catalog.c
  src/common/libretro.c
  src/common/util.c
)
target_include_directories(taiji-osd PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  ${SDL3_INCLUDE_DIRS}
  ${WAYLAND_CLIENT_INCLUDE_DIRS}
  ${X11_INCLUDE_DIRS}
  ${PNG_INCLUDE_DIRS}
)
target_link_libraries(taiji-osd PRIVATE lvgl ${SDL3_LIBRARIES}
  ${WAYLAND_CLIENT_LIBRARIES} ${X11_LIBRARIES} ${XEXT_LIBRARIES} ${PNG_LIBRARIES} m Threads::Threads)
target_compile_definitions(taiji-osd PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}")
target_compile_options(taiji-osd PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
install(TARGETS taiji-osd RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-control
  src/main/control_overlay.c
  src/main/ui_kit.c
  src/common/theme.c
  src/common/theme_auto.c
  src/common/config.c
  src/common/i18n.c
  src/common/util.c
  src/protocol/wlr-layer-shell-unstable-v1-protocol.c
  src/protocol/xdg-shell-protocol.c
)
target_include_directories(taiji-control PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol"
  ${WAYLAND_CLIENT_INCLUDE_DIRS}
)
target_link_libraries(taiji-control PRIVATE lvgl
  ${WAYLAND_CLIENT_LIBRARIES} m Threads::Threads)
target_compile_definitions(taiji-control PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}")
target_compile_options(taiji-control PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
install(TARGETS taiji-control RUNTIME DESTINATION libexec/taiji)


add_executable(taiji-dialog
  src/main/dialog_overlay.c
  src/main/ui_kit.c
  src/common/theme.c
  src/common/theme_auto.c
  src/common/config.c
  src/common/i18n.c
  src/common/util.c
  src/protocol/wlr-layer-shell-unstable-v1-protocol.c
  src/protocol/xdg-shell-protocol.c
)
target_include_directories(taiji-dialog PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol"
  ${WAYLAND_CLIENT_INCLUDE_DIRS}
)
target_link_libraries(taiji-dialog PRIVATE lvgl
  ${WAYLAND_CLIENT_LIBRARIES} m Threads::Threads)
target_compile_definitions(taiji-dialog PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}")
target_compile_options(taiji-dialog PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
install(TARGETS taiji-dialog RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-files
  src/files/files_main.c
  src/files/files_ui.c
  src/files/files_fs.c
  src/files/star_icon.c
  src/common/backend.c
  src/common/theme.c
  src/common/i18n.c
  src/common/config.c
  src/common/catalog.c
  src/common/libretro.c
  src/common/util.c
)
target_include_directories(taiji-files PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/files"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/present"
  ${SDL3_INCLUDE_DIRS}
)
target_link_libraries(taiji-files PRIVATE lvgl taiji-presentshim
  ${SDL3_LIBRARIES} m Threads::Threads)
target_compile_definitions(taiji-files PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}")
target_compile_options(taiji-files PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
install(TARGETS taiji-files RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-store
  src/store/store_main.c
  src/store/store_ui.c
  src/store/store.c
  src/store/store_cache.c
  src/store/backend_pacman.c
  src/store/backend_flatpak.c
  src/common/backend.c
  src/common/theme.c
  src/common/theme_auto.c
  src/common/i18n.c
  src/common/config.c
  src/common/catalog.c
  src/common/libretro.c
  src/common/util.c
)
target_include_directories(taiji-store PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/store"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/present"
  ${SDL3_INCLUDE_DIRS}
)
target_link_libraries(taiji-store PRIVATE lvgl taiji-presentshim
  ${SDL3_LIBRARIES} m Threads::Threads)
target_compile_definitions(taiji-store PRIVATE
  TAIJI_BUILD_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  TAIJI_VERSION="${TAIJI_VERSION}")
target_compile_options(taiji-store PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
install(TARGETS taiji-store RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-hwctl src/main/hwctl.c)
target_compile_options(taiji-hwctl PRIVATE -Wall -Wextra)
install(TARGETS taiji-hwctl RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-smb-helper src/files/smb_helper.c)
target_compile_options(taiji-smb-helper PRIVATE -Wall -Wextra)
install(TARGETS taiji-smb-helper RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-store-helper src/store/pkg_helper.c)
target_compile_options(taiji-store-helper PRIVATE -Wall -Wextra)
install(TARGETS taiji-store-helper RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-update-helper src/main/update_helper.c)
target_compile_options(taiji-update-helper PRIVATE -Wall -Wextra)
install(TARGETS taiji-update-helper RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-files-portal src/files/files_portal.c)
target_include_directories(taiji-files-portal PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/files"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
  ${GIO_INCLUDE_DIRS}
)
target_link_libraries(taiji-files-portal PRIVATE ${GIO_LIBRARIES})
target_compile_options(taiji-files-portal PRIVATE -Wall -Wextra)
install(TARGETS taiji-files-portal RUNTIME DESTINATION libexec/taiji)
install(FILES packaging/portal/taiji.portals
        DESTINATION share/xdg-desktop-portal/portals)
install(FILES packaging/portal/org.freedesktop.impl.portal.desktop.taiji.service
        DESTINATION share/dbus-1/services)

add_executable(taiji-fbcap src/main/fbcap.c)
target_compile_options(taiji-fbcap PRIVATE -Wall -Wextra)
install(TARGETS taiji-fbcap RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-hotkeyd src/main/hotkeyd.c)
target_compile_options(taiji-hotkeyd PRIVATE -Wall -Wextra)
install(TARGETS taiji-hotkeyd RUNTIME DESTINATION libexec/taiji)
install(FILES packaging/systemd/user/taiji-hotkeyd.service
        DESTINATION lib/systemd/user)
install(FILES packaging/udev/99-taiji-input.rules
        DESTINATION lib/udev/rules.d)

# ── USB MTP (vendored uMTP-Responder, separate executables) ─────────────────
file(GLOB_RECURSE UMTP_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/umtp-responder/src/*.c")
add_executable(taiji-mtprd ${UMTP_SOURCES})
target_include_directories(taiji-mtprd PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/umtp-responder/inc")
target_compile_options(taiji-mtprd PRIVATE -w)
target_link_libraries(taiji-mtprd PRIVATE pthread rt)
install(TARGETS taiji-mtprd RUNTIME DESTINATION libexec/taiji)

add_executable(taiji-mtpd src/mtp/taiji_mtpd.c)
target_compile_options(taiji-mtpd PRIVATE -Wall -Wextra)
target_link_libraries(taiji-mtpd PRIVATE pthread)
install(TARGETS taiji-mtpd RUNTIME DESTINATION libexec/taiji)
install(FILES packaging/systemd/system/taiji-mtpd.service
        packaging/systemd/system/taiji-logout-picker.service
        DESTINATION lib/systemd/system)
