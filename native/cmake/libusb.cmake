# libusb for Android and Windows, built from third_party/libusb (v1.0.29) as a static library, usb-1.0-static: where
# there is that target, devourer links it (patches/devourer-0001-playrx-usb.patch) and looks for no other.
set(_lu ${FPVDROID_ROOT}/third_party/libusb)
if(ANDROID)
  set(_lu_config ${_lu}/android)
  set(_lu_os linux_usbfs linux_netlink events_posix threads_posix)
else()
  set(_lu_config ${_lu}/msvc)
  set(_lu_os windows_common windows_usbdk windows_winusb events_windows threads_windows)
endif()
list(TRANSFORM _lu_os REPLACE "(.+)" "${_lu}/libusb/os/\\1.c")
add_library(usb-1.0-static STATIC
  ${_lu}/libusb/core.c ${_lu}/libusb/descriptor.c ${_lu}/libusb/hotplug.c ${_lu}/libusb/io.c
  ${_lu}/libusb/strerror.c ${_lu}/libusb/sync.c ${_lu_os})
target_include_directories(usb-1.0-static PRIVATE ${_lu_config} ${_lu}/libusb/os)
target_include_directories(usb-1.0-static PUBLIC ${_lu}/libusb)
target_compile_options(usb-1.0-static PRIVATE -w)
if(ANDROID)
  target_link_libraries(usb-1.0-static PUBLIC log)
endif()
