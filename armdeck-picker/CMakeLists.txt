cmake_minimum_required(VERSION 3.16)
project(armdeck_picker VERSION 0.1.0 LANGUAGES C)

# Independent build. This project deliberately does not include the taiji
# CMakeLists.txt and installs nothing into the taiji payload.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
# lv_conf.h enables the LVGL libpng decoder.
pkg_check_modules(PNG REQUIRED libpng)

# In the repository the vendored LVGL lives one level up. Source tarballs for
# packaging carry their own copy at armdeck-picker/third_party/lvgl.
set(LVGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl")
if(NOT EXISTS "${LVGL_DIR}/src")
  set(LVGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/lvgl")
endif()
if(NOT EXISTS "${LVGL_DIR}/src")
  message(FATAL_ERROR "LVGL sources not found (looked next to and above armdeck-picker)")
endif()

file(GLOB_RECURSE LVGL_SOURCES CONFIGURE_DEPENDS
  "${LVGL_DIR}/src/*.c"
)
# macOS/Finder duplicate files must never be compiled.
list(FILTER LVGL_SOURCES EXCLUDE REGEX "[ ]2\\.c$")

add_library(lvgl STATIC ${LVGL_SOURCES})
target_include_directories(lvgl PUBLIC
  "${LVGL_DIR}"
  "${LVGL_DIR}/include"
  ${PNG_INCLUDE_DIRS}
)
target_link_libraries(lvgl PUBLIC ${PNG_LIBRARIES})
target_compile_definitions(lvgl PUBLIC
  LV_CONF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h"
)
target_compile_options(lvgl PRIVATE -w)

set(PICKER_FONT "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/TaijiCJK.ttf")
  set(PICKER_FONT "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/TaijiCJK.ttf")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../assets/fonts/TaijiCJK.ttf")
  set(PICKER_FONT "${CMAKE_CURRENT_SOURCE_DIR}/../assets/fonts/TaijiCJK.ttf")
endif()

add_executable(armdeck-picker
  src/main.c
  src/sessions.c
)
target_include_directories(armdeck-picker PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  ${SDL2_INCLUDE_DIRS}
)
target_link_directories(armdeck-picker PRIVATE ${SDL2_LIBRARY_DIRS})
target_link_libraries(armdeck-picker PRIVATE
  lvgl ${SDL2_LIBRARIES} m Threads::Threads
)
target_compile_definitions(armdeck-picker PRIVATE
  TAIJI_PICKER_BUILD_FONT="${PICKER_FONT}"
)
target_compile_options(armdeck-picker PRIVATE
  -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
)

install(TARGETS armdeck-picker RUNTIME DESTINATION bin)
if(PICKER_FONT)
  # Bundle the CJK font so Chinese session names work even on images without
  # Noto CJK. Runtime search prefers this copy when present.
  install(FILES "${PICKER_FONT}"
          DESTINATION share/armdeck-picker RENAME TaijiCJK.ttf)
  set(PICKER_FONT_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/OFL.txt")
  if(EXISTS "${PICKER_FONT_LICENSE}")
    install(FILES "${PICKER_FONT_LICENSE}"
            DESTINATION share/licenses/armdeck-picker)
  endif()
endif()
install(FILES packaging/systemd/armdeck-picker.service
        DESTINATION lib/systemd/system)
install(FILES packaging/systemd/90-armdeck-picker.preset
        DESTINATION lib/systemd/system-preset)
install(FILES packaging/systemd/README
        DESTINATION share/doc/armdeck-picker)
