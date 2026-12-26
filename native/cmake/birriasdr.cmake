# BirriaSDR (third_party/birriasdr, MIT): raw I/Q from a MediaTek MT7921AU over libusb, with a program of its own on the
# chip. Its sources alone, as a static library: its CMakeLists.txt builds a shared one, with a libusb it finds itself.
set(_bs ${FPVDROID_ROOT}/third_party/birriasdr)
if(NOT EXISTS ${_bs}/include/birriasdr.h)
  message(FATAL_ERROR "third_party/birriasdr is empty: git submodule update --init third_party/birriasdr")
endif()
add_library(birriasdr STATIC
  ${_bs}/src/device.c ${_bs}/src/io.c ${_bs}/src/usb.c ${_bs}/src/usb_stream.c ${_bs}/src/stream.c
  ${_bs}/src/chips/mt7921_boot.c ${_bs}/src/chips/mt7921_rf.c ${_bs}/src/chips/mt7921_tune.c
  ${_bs}/src/chips/mt7921_gain.c ${_bs}/src/chips/mt7921_capture.c ${_bs}/src/chips/mt7921_filter.c
  ${_bs}/src/chips/mt7921_frame.c ${_bs}/src/chips/mt7925.c)
target_include_directories(birriasdr PUBLIC ${_bs}/include PRIVATE ${_bs}/src)
target_compile_features(birriasdr PRIVATE c_std_11)
target_compile_definitions(birriasdr PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(birriasdr PRIVATE -O2 -Wall -Wextra)
if(ANDROID)
  target_link_libraries(birriasdr PRIVATE usb-1.0-static)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(KP_LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
  find_package(Threads REQUIRED)
  target_link_libraries(birriasdr PRIVATE PkgConfig::KP_LIBUSB Threads::Threads)
endif()
