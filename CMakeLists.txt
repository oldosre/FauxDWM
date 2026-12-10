cmake_minimum_required(VERSION 3.15)
project(fauxdwm CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
  message(FATAL_ERROR "fauxdwm is a Windows program. Use a Windows build or a MinGW cross toolchain.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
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
