# The window: HDZero's OSD font inside the program, and what frame_win.cpp takes of Windows.
desk_embed(desk_shell ${CMAKE_CURRENT_SOURCE_DIR}/../android/app/src/main/assets/osd/BTFL_000.bmp shell/osd_font.h kOsdFont)
if(WIN32)
  target_link_libraries(desk_shell PUBLIC comctl32 dwmapi)
endif()
