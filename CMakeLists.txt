cmake_minimum_required(VERSION 3.15)
project(fauxdwm CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------- Linux / X11: fauxwm
if(UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FXWM REQUIRED x11 xrender xcomposite xdamage xfixes xext xrandr cairo)
  add_executable(fauxwm linux/fauxwm.cpp linux/fxplat_x11.h fxcore.h fxthemes.h fxmetacity.h fxmsstyles.h fxluna.h fxgpu.h)
  target_include_directories(fauxwm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/linux ${FXWM_INCLUDE_DIRS})
  target_compile_options(fauxwm PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter ${FXWM_CFLAGS_OTHER})
  target_link_libraries(fauxwm PRIVATE ${FXWM_LIBRARIES})
  target_link_directories(fauxwm PRIVATE ${FXWM_LIBRARY_DIRS})
  include(GNUInstallDirs)
  install(TARGETS fauxwm RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES linux/fauxwm.desktop DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/xsessions)

  # Wayland: a Weston 13 shell plugin (optional; needs libweston-13-dev, wayland-protocols, wayland-scanner)
  pkg_check_modules(FXWL QUIET weston libweston-13 wayland-server wayland-client wayland-cursor xcb cairo pixman-1 wayland-protocols)
  find_program(WAYLAND_SCANNER wayland-scanner)
  if(FXWL_FOUND AND WAYLAND_SCANNER)
    pkg_get_variable(WLPROT wayland-protocols pkgdatadir)
    set(GEN ${CMAKE_CURRENT_BINARY_DIR}/wlgen)
    file(MAKE_DIRECTORY ${GEN})
    function(fx_scan kind xml out)
      add_custom_command(OUTPUT ${GEN}/${out} COMMAND ${WAYLAND_SCANNER} ${kind} ${WLPROT}/${xml} ${GEN}/${out} DEPENDS ${WLPROT}/${xml})
    endfunction()
    fx_scan(server-header unstable/xdg-decoration/xdg-decoration-unstable-v1.xml xdg-decoration-unstable-v1-server-protocol.h)
    fx_scan(private-code unstable/xdg-decoration/xdg-decoration-unstable-v1.xml xdg-decoration-unstable-v1-protocol.c)
    fx_scan(private-code stable/xdg-shell/xdg-shell.xml xdg-shell-protocol.c)
    fx_scan(client-header stable/viewporter/viewporter.xml viewporter-client-protocol.h)
    fx_scan(private-code stable/viewporter/viewporter.xml viewporter-protocol.c)
    add_library(fauxwm-shell MODULE wayland/fauxwm-shell.cpp
      ${GEN}/xdg-decoration-unstable-v1-protocol.c ${GEN}/xdg-shell-protocol.c ${GEN}/viewporter-protocol.c
      ${GEN}/xdg-decoration-unstable-v1-server-protocol.h ${GEN}/viewporter-client-protocol.h)
    set_target_properties(fauxwm-shell PROPERTIES PREFIX "" POSITION_INDEPENDENT_CODE ON)
    target_include_directories(fauxwm-shell PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/linux ${GEN} ${FXWL_INCLUDE_DIRS})
    target_compile_options(fauxwm-shell PRIVATE -Wno-narrowing -Wno-invalid-offsetof -Wno-unused-parameter -Wno-missing-field-initializers ${FXWL_CFLAGS_OTHER})
    target_link_libraries(fauxwm-shell PRIVATE ${FXWL_LIBRARIES})
    target_link_directories(fauxwm-shell PRIVATE ${FXWL_LIBRARY_DIRS})
    install(TARGETS fauxwm-shell LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/fauxwm)
    install(PROGRAMS wayland/fauxwm-wayland DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES wayland/fauxwm-wayland.desktop DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/wayland-sessions)
  else()
    message(STATUS "Weston 13 development files not found: skipping the Wayland plugin")
  endif()
  return()
endif()

if(NOT WIN32)
  message(FATAL_ERROR "fauxdwm builds on Windows (fauxdwm.exe) and Linux/X11 (fauxwm).")
endif()

add_executable(fauxdwm WIN32 fauxdwm.cpp fxcore.h fxthemes.h fxmetacity.h fxmsstyles.h fxgpu.h fxd3d.h)

# vendored WinRT headers (Windows.Graphics.Capture); MSVC users with a recent SDK can ignore them
target_include_directories(fauxdwm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/winrt)
target_compile_definitions(fauxdwm PRIVATE UNICODE _UNICODE)

if(MSVC)
  target_compile_options(fauxdwm PRIVATE /EHsc /W3 /utf-8)
  # the SDK's own WinRT headers win over the vendored copies
  target_include_directories(fauxdwm BEFORE PRIVATE "$ENV{WindowsSdkDir}Include/$ENV{WindowsSDKVersion}winrt")
else()
  target_compile_options(fauxdwm PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
  target_link_options(fauxdwm PRIVATE -static -Wl,--subsystem,windows)
endif()

target_link_libraries(fauxdwm PRIVATE
  dwmapi gdiplus gdi32 user32 shell32 ole32 advapi32 shlwapi uuid d3d11 dxgi dcomp)

# Optional: the Linux-side comparison harness (software renderer vs. the shader's CPU reference)
# is built natively, not with this file: see h/gpuharness.cpp.
