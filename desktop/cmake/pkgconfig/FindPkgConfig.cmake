# In place of CMake's own FindPkgConfig, for devourer's `pkg_check_modules(libusb REQUIRED IMPORTED_TARGET libusb-1.0)`:
# the libusb this build makes itself (../deps.cmake: fpv_usb), which it links by name. For any other module CMake's own is
# loaded in its turn (Linux: egl, wayland-client ...).
set(PkgConfig_FOUND TRUE)
macro(pkg_check_modules prefix)
  if("${ARGN}" MATCHES "libusb-1.0")
    set(${prefix}_FOUND TRUE)
    set(${prefix}_INCLUDE_DIRS ${FPV_LIBUSB_INCLUDE})
    set(${prefix}_LIBRARIES)
    if(NOT TARGET PkgConfig::${prefix})
      add_library(PkgConfig::${prefix} INTERFACE IMPORTED GLOBAL)
      target_include_directories(PkgConfig::${prefix} INTERFACE ${FPV_LIBUSB_INCLUDE})
    endif()
  else()
    include(${CMAKE_ROOT}/Modules/FindPkgConfig.cmake)  # (its pkg_check_modules takes the place of this one)
    pkg_check_modules(${prefix} ${ARGN})
  endif()
endmacro()
