cmake_minimum_required(VERSION 3.16)
project(armdeck_install_gui VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

add_executable(armdeck-install-gui
  src/main.cpp
  src/installer_cli.cpp
  src/wizard.cpp
)
target_include_directories(armdeck-install-gui PRIVATE src ${SDL2_INCLUDE_DIRS})
target_link_directories(armdeck-install-gui PRIVATE ${SDL2_LIBRARY_DIRS})
target_link_libraries(armdeck-install-gui PRIVATE
  Qt6::Widgets ${SDL2_LIBRARIES}
)
target_compile_definitions(armdeck-install-gui PRIVATE
  ARMDECK_INSTALL_BIN="/usr/local/bin/armdeck-install"
)
target_compile_options(armdeck-install-gui PRIVATE -Wall -Wextra -Wno-unused-parameter)

install(TARGETS armdeck-install-gui RUNTIME DESTINATION bin)
install(FILES packaging/desktop/armdeck-install-gui.desktop
        DESTINATION share/applications)
