# The window: HDZero's OSD font inside the program, and what frame_win.cpp takes of Windows.
set(DESK_OSD_FONT ${CMAKE_CURRENT_SOURCE_DIR}/../android/app/src/main/assets/osd/BTFL_000.bmp)
add_custom_command(OUTPUT ${DESK_GEN}/osd_font.gen.cpp
  COMMAND ${CMAKE_COMMAND} -DIN=${DESK_OSD_FONT} -DOUT=${DESK_GEN}/osd_font.gen.cpp -DHEADER=shell/osd_font.h
          -DNAME=kOsdFont -P ${CMAKE_CURRENT_LIST_DIR}/embed.cmake
  DEPENDS ${DESK_OSD_FONT} ${CMAKE_CURRENT_LIST_DIR}/embed.cmake)
target_sources(desk_shell PRIVATE ${DESK_GEN}/osd_font.gen.cpp)
if(WIN32)
  target_link_libraries(desk_shell PUBLIC comctl32 dwmapi)
endif()
