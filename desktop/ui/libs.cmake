# The menu's libraries: the fonts inside the program, and SDL for sdl_input.cpp (the one file here that knows the window).
set(DESK_FONTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts)
add_custom_command(OUTPUT ${DESK_GEN}/fonts.gen.cpp
  COMMAND ${CMAKE_COMMAND} -DOUT=${DESK_GEN}/fonts.gen.cpp -DFOLDER=${DESK_FONTS} -P ${CMAKE_CURRENT_LIST_DIR}/embed.cmake
  DEPENDS ${DESK_FONTS}/Inter-Regular.ttf ${DESK_FONTS}/Inter-Medium.ttf ${CMAKE_CURRENT_LIST_DIR}/embed.cmake)
target_sources(desk_ui PRIVATE ${DESK_GEN}/fonts.gen.cpp)
target_link_libraries(desk_ui PUBLIC fpv_sdl)
