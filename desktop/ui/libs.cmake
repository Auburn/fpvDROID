# The menu's libraries: the fonts inside the program, and SDL for sdl_input.cpp (the one file here that knows the window).
desk_embed(desk_ui ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf ui/fonts.h kInterRegular)
desk_embed(desk_ui ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-Medium.ttf ui/fonts.h kInterMedium)
target_link_libraries(desk_ui PUBLIC fpv_sdl)
