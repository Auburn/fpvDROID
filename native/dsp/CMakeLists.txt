# The decoders and what else needs no hardware, for the app and the desktop tools (../CMakeLists.txt) and for the web
# version (../../web/CMakeLists.txt): the one list there is.
add_library(fpvdroid_dsp STATIC video.cpp acquire.cpp burst_lock.cpp carrier_lines.cpp carrier_span.cpp
            carrier_strength.cpp carrier_track.cpp colour_cells.cpp channel_filter.cpp dc_restore.cpp deinterlace.cpp
            drawn_levels.cpp even_fir.cpp field_rhythm.cpp filter_colour.cpp fold.cpp frame_comb.cpp front_end.cpp
            line_clock.cpp line_draw.cpp line_hold.cpp line_separator.cpp noise_filter.cpp picture_filters.cpp
            picture_levels.cpp spectrum.cpp step_grid.cpp digital.cpp wifi.cpp sync_levels.cpp torn_lines.cpp
            unfold.cpp vert_sync.cpp demodulator.cpp colour_reference.cpp log.cpp)
target_include_directories(fpvdroid_dsp PUBLIC .)
target_compile_options(fpvdroid_dsp PRIVATE -O3 -ffast-math -Wall -Wextra)
if(ANDROID)
  target_link_libraries(fpvdroid_dsp PUBLIC log)
endif()
# HDZero: kepyur's decoder (hdz/README.md). -ffast-math lets complex multiplies inline (no NaN-checking
# __mulsc3) and float sums vectorise
add_library(hdz_dsp STATIC hdz/tables.cpp hdz/blocks.cpp hdz/resample.cpp hdz/fft.cpp hdz/frontend.cpp hdz/channel.cpp
            hdz/datalink.cpp hdz/hdz.cpp hdz/select.cpp hdz/prefix.cpp hdz/doubt.cpp hdz/frames.cpp hdz/skip_count.cpp
            hdz/mrc.cpp hdz/pilots.cpp hdz/sequences.cpp hdz/symbol.cpp)
target_include_directories(hdz_dsp PUBLIC hdz)
target_link_libraries(hdz_dsp PUBLIC fpvdroid_dsp)  # (select.cpp: the noise floors' FFT, spectrum.h)
target_compile_options(hdz_dsp PRIVATE -O3 -ffast-math -Wall -Wextra)
