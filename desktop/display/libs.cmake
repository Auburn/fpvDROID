# What drawing takes of each system.
if(WIN32)
  target_link_libraries(desk_display PUBLIC d3d11 dxgi dxguid d3dcompiler dwmapi user32)
endif()
if(UNIX AND NOT APPLE)
  # Debian's names: libegl-dev libgles-dev libwayland-dev (wayland-scanner is in libwayland-bin) libx11-dev libxrandr-dev
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DESK_GLES REQUIRED IMPORTED_TARGET egl glesv2 wayland-client wayland-egl x11 xrandr)
  pkg_check_modules(DESK_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)  # for tests/display_wayland_tests.cpp alone
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  set(DESK_WAYLAND ${CMAKE_CURRENT_BINARY_DIR}/wayland)
  file(MAKE_DIRECTORY ${DESK_WAYLAND})
  foreach(p presentation-time tearing-control-v1)
    set(xml ${CMAKE_CURRENT_SOURCE_DIR}/display/wayland/${p}.xml)
    add_custom_command(OUTPUT ${DESK_WAYLAND}/${p}-client-protocol.h ${DESK_WAYLAND}/${p}-server-protocol.h
                              ${DESK_WAYLAND}/${p}-protocol.c
      COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${DESK_WAYLAND}/${p}-client-protocol.h
      COMMAND ${WAYLAND_SCANNER} server-header ${xml} ${DESK_WAYLAND}/${p}-server-protocol.h
      COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${DESK_WAYLAND}/${p}-protocol.c
      DEPENDS ${xml})
    target_sources(desk_display PRIVATE ${DESK_WAYLAND}/${p}-client-protocol.h ${DESK_WAYLAND}/${p}-protocol.c)
  endforeach()
  target_include_directories(desk_display PRIVATE ${DESK_WAYLAND})
  target_compile_definitions(desk_display PRIVATE EGL_NO_X11)  # else egl.h brings Xlib's names: None, Status, Always
  target_link_libraries(desk_display PUBLIC PkgConfig::DESK_GLES)
endif()
if(APPLE)
  target_compile_options(desk_display PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(desk_display PUBLIC "-framework Metal" "-framework QuartzCore" "-framework AppKit"
                        "-framework Foundation" "-framework CoreGraphics")
endif()
