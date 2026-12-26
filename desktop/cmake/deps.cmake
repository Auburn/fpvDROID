# What the desktop app takes from elsewhere, each at one version with its hash: fetched at the first configure, or taken
# from a folder already there (-DFETCHCONTENT_SOURCE_DIR_SDL3=... and so on). Licences: all fit GPL-2.0-only, which
# Apache-2.0, GPL-3.0-only and LGPL-3.0-only do not (THIRD_PARTY_NOTICES.md). The exception is not fetched: the headers of
# EGL on Linux, which are the system's own and Apache-2.0.
include(FetchContent)

FetchContent_Declare(sdl3  # zlib
  URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
  URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427)
FetchContent_Declare(imgui  # MIT
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz
  URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af)
# LGPL-2.1-or-later. Not third_party/libusb (1.0.29), which is what the phones run: 1.0.30 brings RAW_IO to WinUSB,
# without which 40 MS/s does not hold there, and hotplug on Windows.
FetchContent_Declare(libusb
  URL https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
  URL_HASH SHA256=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf)

# ---- SDL3: the window, input and dialogs. Its rendering, sound and the rest are left out (Vulkan and OpenGL also for their
# headers, some of which are Apache-2.0: display/ has its own way to the screen). An installed one is taken where there is
# one to be found (-DSDL3_DIR=..., a Linux distribution's): its own configure takes minutes on Windows. ----
find_package(SDL3 3.4 CONFIG QUIET)
if(NOT SDL3_FOUND)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  foreach(off AUDIO RENDER CAMERA HAPTIC SENSOR POWER GPU VULKAN OPENGL OPENGLES)
    set(SDL_${off} OFF CACHE BOOL "" FORCE)
  endforeach()
  FetchContent_MakeAvailable(sdl3)
endif()
add_library(fpv_sdl INTERFACE)
if(TARGET SDL3::SDL3-static)
  target_link_libraries(fpv_sdl INTERFACE SDL3::SDL3-static)
else()
  target_link_libraries(fpv_sdl INTERFACE SDL3::SDL3)
endif()

# ---- Dear ImGui: layout, input and text of the menu. No renderer of its own: ui/raster.cpp draws what it asks for. ----
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
  FetchContent_MakeAvailable(imgui)
endif()
add_library(fpv_imgui STATIC ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
            ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp)
target_include_directories(fpv_imgui PUBLIC ${imgui_SOURCE_DIR})
target_compile_definitions(fpv_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEMO_WINDOWS)
target_compile_options(fpv_imgui PRIVATE -O2 -w)

# ---- libusb, from source, static ----
FetchContent_GetProperties(libusb)
if(NOT libusb_POPULATED)
  FetchContent_MakeAvailable(libusb)
endif()
set(_lu ${libusb_SOURCE_DIR})
set(_lu_src ${_lu}/libusb/core.c ${_lu}/libusb/descriptor.c ${_lu}/libusb/hotplug.c ${_lu}/libusb/io.c
    ${_lu}/libusb/strerror.c ${_lu}/libusb/sync.c)
if(WIN32)
  list(APPEND _lu_src ${_lu}/libusb/os/events_windows.c ${_lu}/libusb/os/threads_windows.c
       ${_lu}/libusb/os/windows_common.c ${_lu}/libusb/os/windows_usbdk.c ${_lu}/libusb/os/windows_winusb.c
       ${_lu}/libusb/os/windows_hotplug.c)
  set(_lu_config ${_lu}/msvc)
elseif(APPLE)
  list(APPEND _lu_src ${_lu}/libusb/os/darwin_usb.c ${_lu}/libusb/os/events_posix.c ${_lu}/libusb/os/threads_posix.c)
  set(_lu_config ${_lu}/Xcode)
else()
  list(APPEND _lu_src ${_lu}/libusb/os/linux_usbfs.c ${_lu}/libusb/os/linux_netlink.c
       ${_lu}/libusb/os/events_posix.c ${_lu}/libusb/os/threads_posix.c)
  set(_lu_config ${_lu}/android)  # (its config.h is that of a Linux without udev)
endif()
add_library(fpv_usb STATIC ${_lu_src})
target_include_directories(fpv_usb PRIVATE ${_lu_config} ${_lu}/libusb/os)
target_include_directories(fpv_usb PUBLIC ${_lu}/libusb)
if(NOT WIN32)  # devourer names it as an installed one lies there: <libusb-1.0/libusb.h>
  file(COPY ${_lu}/libusb/libusb.h DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/libusb-include/libusb-1.0)
  target_include_directories(fpv_usb PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/libusb-include)
endif()
target_compile_options(fpv_usb PRIVATE -O2 -w)
if(WIN32)
  target_compile_definitions(fpv_usb PRIVATE LIBUSB_WINDOWS_HOTPLUG)
  # the thread every finished transfer comes through, ahead of the others (why: there). platform_tests looks that it is
  set_source_files_properties(${_lu}/libusb/os/windows_common.c PROPERTIES
                              COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/../platform/usb_thread.h")
endif()
if(APPLE)
  target_link_libraries(fpv_usb PUBLIC "-framework IOKit" "-framework CoreFoundation" "-framework Security" objc)
elseif(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(fpv_usb PUBLIC Threads::Threads)
endif()
# devourer asks pkg-config for libusb-1.0: cmake/pkgconfig answers for this one, with no pkg-config on the machine
set(FPV_LIBUSB_INCLUDE ${_lu}/libusb)
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_LIST_DIR}/pkgconfig)
