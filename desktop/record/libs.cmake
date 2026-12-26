# What the DVR needs of each system's own.
if(WIN32)
  # Media Foundation itself is loaded when it is wanted (encoder_win.cpp); these are its GUIDs, and COM
  target_link_libraries(desk_record PUBLIC mfuuid ole32 d3d11 dxgi)
endif()
if(APPLE)
  target_compile_options(desk_record PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(desk_record PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
                        "-framework VideoToolbox" "-framework CoreFoundation" "-framework Foundation")
endif()
# every pixel of every picture goes through it
set_source_files_properties(record/clip_picture.cpp PROPERTIES COMPILE_OPTIONS -O3)
