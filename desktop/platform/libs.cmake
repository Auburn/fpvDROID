# What the platform folder takes of each system.
if(WIN32)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/driver ${CMAKE_CURRENT_BINARY_DIR}/driver)
  target_link_libraries(desk_platform PUBLIC desk_driver avrt winhttp winmm shell32 user32 ole32 dbghelp version)
elseif(NOT APPLE)
  target_link_libraries(desk_platform PUBLIC ${CMAKE_DL_LIBS})
  # beside the program, where a build folder's finds it (a package has it in lib/fpvdroid/)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/linux/fpvdroid-setup-adapter
                 ${CMAKE_CURRENT_BINARY_DIR}/fpvdroid-setup-adapter COPYONLY)
endif()
if(APPLE)
  target_compile_options(desk_platform PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(desk_platform PUBLIC "-framework AppKit" "-framework Foundation" "-framework Metal"
                        "-framework CoreGraphics")
endif()
