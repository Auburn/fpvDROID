# libusb as a static library, usb-1.0-static, from the sources in KP_LIBUSB: third_party/libusb (v1.0.30) for Android and
# Windows, the same version as the desktop app fetches it on every system (desktop/cmake/deps.cmake). Where there is that
# target, devourer links it (patches/devourer-0001-playrx-usb.patch) and looks for no other.
if(NOT KP_LIBUSB)
  set(KP_LIBUSB ${FPVDROID_ROOT}/third_party/libusb)
endif()
set(_lu ${KP_LIBUSB})
if(WIN32)
  set(_lu_config ${_lu}/msvc)
  set(_lu_os windows_common windows_hotplug windows_usbdk windows_winusb events_windows threads_windows)
elseif(APPLE)
  set(_lu_config ${_lu}/Xcode)
  set(_lu_os darwin_usb events_posix threads_posix)
else()
  set(_lu_config ${_lu}/android)  # (its config.h is that of any Linux without udev)
  set(_lu_os linux_usbfs linux_netlink events_posix threads_posix)
endif()
list(TRANSFORM _lu_os REPLACE "(.+)" "${_lu}/libusb/os/\\1.c")
add_library(usb-1.0-static STATIC
  ${_lu}/libusb/core.c ${_lu}/libusb/descriptor.c ${_lu}/libusb/hotplug.c ${_lu}/libusb/io.c
  ${_lu}/libusb/strerror.c ${_lu}/libusb/sync.c ${_lu_os})
target_include_directories(usb-1.0-static PRIVATE ${_lu_config} ${_lu}/libusb/os)
target_include_directories(usb-1.0-static PUBLIC ${_lu}/libusb)
target_compile_options(usb-1.0-static PRIVATE -w)
if(WIN32)
  target_compile_definitions(usb-1.0-static PRIVATE LIBUSB_WINDOWS_HOTPLUG)  # windows_hotplug.c does not compile without
endif()
if(ANDROID)
  target_link_libraries(usb-1.0-static PUBLIC log)
elseif(APPLE)
  target_link_libraries(usb-1.0-static PUBLIC "-framework IOKit" "-framework CoreFoundation" "-framework Security" objc)
elseif(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(usb-1.0-static PUBLIC Threads::Threads)
  # devourer names it there as an installed one lies: <libusb-1.0/libusb.h>
  file(COPY ${_lu}/libusb/libusb.h DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/libusb-include/libusb-1.0)
  target_include_directories(usb-1.0-static PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/libusb-include)
endif()
