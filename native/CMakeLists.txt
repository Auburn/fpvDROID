cmake_minimum_required(VERSION 3.22)
project(fpvdroid C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(FPVDROID_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
option(FPVDROID_RADIO "Build the radio (wifi-sdr + devourer + libusb)" ON)

add_subdirectory(dsp)  # the decoders: no hardware

# ---- the picture on screen: an OpenGL ES 3 renderer (the app's Surface; off screen in kp_render) ----
if(ANDROID)
  # ... and what the app's screen (render/screen.h) has besides: the display's timing, front-buffer drawing
  add_library(fpvdroid_render STATIC render/video_renderer.cpp render/no_signal.cpp render/latency.cpp
              render/display_timing.cpp render/front_buffer.cpp)
  target_link_libraries(fpvdroid_render PUBLIC fpvdroid_dsp GLESv3 EGL)
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(KP_GLES IMPORTED_TARGET QUIET egl glesv2)  # e.g. Mesa: libegl-dev libgles-dev
  endif()
  if(KP_GLES_FOUND)
    add_library(fpvdroid_render STATIC render/video_renderer.cpp render/no_signal.cpp render/latency.cpp)
    target_link_libraries(fpvdroid_render PUBLIC fpvdroid_dsp PkgConfig::KP_GLES)
  endif()
endif()
if(TARGET fpvdroid_render)
  target_include_directories(fpvdroid_render PUBLIC render)
  target_compile_options(fpvdroid_render PRIVATE -O2 -Wall -Wextra)
endif()

# ---- radio ----
if(FPVDROID_RADIO)
  if(ANDROID)
    include(cmake/libusb_android.cmake)  # libusb from source + a pkg-config file devourer can find
  endif()
  # wifi-sdr assembles the on-chip streamer with mipsel binutils (shell.nix: FPVDROID_MIPS_PREFIX)
  if(DEFINED ENV{FPVDROID_MIPS_PREFIX})
    set(MIPS_AS "$ENV{FPVDROID_MIPS_PREFIX}as" CACHE FILEPATH "")
    set(MIPS_LD "$ENV{FPVDROID_MIPS_PREFIX}ld" CACHE FILEPATH "")
    set(MIPS_OBJCOPY "$ENV{FPVDROID_MIPS_PREFIX}objcopy" CACHE FILEPATH "")
  endif()
  include(cmake/patches.cmake)  # Play RX's wifi-sdr + devourer patches (patches/), applied once
  add_subdirectory(${FPVDROID_ROOT}/third_party/wifi-sdr wifi-sdr EXCLUDE_FROM_ALL)
  if(ANDROID)
    target_link_libraries(devourer PUBLIC usb-1.0-static)
  endif()
  include(radio/sources.cmake)
  add_library(fpvdroid_radio STATIC ${FPVDROID_RADIO_SOURCES})
  target_include_directories(fpvdroid_radio PUBLIC radio)
  target_link_libraries(fpvdroid_radio PUBLIC fpvdroid_dsp hdz_dsp wsdrcore)
  target_compile_options(fpvdroid_radio PRIVATE -O2 -Wall -Wextra)
endif()

# wifi-sdr's pk48 (header only: src/pk48.h), the IQ capture's packing (radio/capture_pack.h) and its reading back
# (tools/iq_file.h), with the radio or without it. Last on a target's path: wifi-sdr's src has a recording.h of its own.
add_library(wsdr_pk48 INTERFACE)
target_include_directories(wsdr_pk48 INTERFACE ${FPVDROID_ROOT}/third_party/wifi-sdr/src)

# ---- desktop tools ----
if(NOT ANDROID)
  find_package(Threads REQUIRED)
  add_executable(kp_replay tools/kp_replay.cpp)
  target_include_directories(kp_replay PRIVATE radio)  # capture_pack.h: the LA words (tools/iq_file.h)
  target_link_libraries(kp_replay PRIVATE fpvdroid_dsp wsdr_pk48)
  target_compile_options(kp_replay PRIVATE -O2 -Wall)
  add_executable(kp_gen tools/kp_gen.cpp)  # a synthetic transmitter: recordings to test with, no hardware
  target_link_libraries(kp_gen PRIVATE fpvdroid_dsp hdz_dsp)  # the digital transmitter's FFT; HDZero's tables
  target_compile_options(kp_gen PRIVATE -O2 -Wall)
  # the HDZero decoder over a recording (kepyur's hdz_replay, with the VTX's modes and the app's OSD drawing)
  add_executable(hdz_replay tools/hdz_replay.cpp radio/osd_draw.cpp)
  target_include_directories(hdz_replay PRIVATE radio dsp)
  target_link_libraries(hdz_replay PRIVATE hdz_dsp wsdr_pk48)
  target_compile_options(hdz_replay PRIVATE -O2 -Wall)
  if(TARGET fpvdroid_render)
    add_executable(kp_render tools/kp_render.cpp)  # the app's renderer off screen (needs EGL + OpenGL ES 3)
    target_link_libraries(kp_render PRIVATE fpvdroid_render)
    target_compile_options(kp_render PRIVATE -O2 -Wall)
  endif()
  if(FPVDROID_RADIO)
    add_executable(kp_live tools/kp_live.cpp)
    target_link_libraries(kp_live PRIVATE fpvdroid_radio Threads::Threads)
    target_compile_options(kp_live PRIVATE -O2 -Wall)
    # kp_live with a simulated receiver that plays a recording back as a tunable adapter (KP_SIM_FILE):
    # the scan -> pick -> watch flow end to end without hardware. sim_receiver.o supplies every
    # wsdr::Receiver symbol, so the archive's receiver.o is never pulled in.
    add_executable(kp_sim tools/kp_live.cpp ${FPVDROID_RADIO_SOURCES} tools/sim_receiver.cpp)
    target_include_directories(kp_sim PRIVATE radio)
    target_link_libraries(kp_sim PRIVATE fpvdroid_dsp hdz_dsp wsdrcore Threads::Threads)
    target_compile_options(kp_sim PRIVATE -O2 -Wall)
  endif()
endif()

# ---- unit tests (desktop only): ctest --test-dir <build dir> -j <how many at once> ----
if(NOT ANDROID)
  enable_testing()
  # A test program whose cases have names (tests/cases.h) gets a ctest entry a case, NAME.CASE, the program run with
  # that case alone: ctest -j then runs its cases side by side. ctest asks the program for the names when it runs
  # (cmake/case_tests.cmake), as CMake's gtest_discover_tests does.
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/cmake/case_tests.cmake)
  function(kp_case_tests name target)
    set(entries ${CMAKE_CURRENT_BINARY_DIR}/${name}_cases.cmake)
    file(GENERATE OUTPUT ${entries} CONTENT "kp_case_entries(${name} \"$<TARGET_FILE:${target}>\")\n")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${entries})
  endfunction()
  # the radio's rules that need no adapter: the sources themselves, so this builds with FPVDROID_RADIO off too
  add_executable(kp_radio_tests tests/radio_tests.cpp radio/fallback_policy.cpp radio/frame_gate.cpp
                 radio/analog_gain.cpp radio/gain_control.cpp radio/recording.cpp radio/steps.cpp)
  target_include_directories(kp_radio_tests PRIVATE radio tests tools)
  target_link_libraries(kp_radio_tests PRIVATE fpvdroid_dsp Threads::Threads wsdr_pk48)
  target_compile_options(kp_radio_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME radio COMMAND kp_radio_tests)
  # ... what the USB check counts of a stream
  add_executable(kp_stream_test_tests tests/stream_test_tests.cpp radio/stream_test.cpp radio/fallback_policy.cpp)
  target_include_directories(kp_stream_test_tests PRIVATE radio)
  target_link_libraries(kp_stream_test_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_stream_test_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(stream_test kp_stream_test_tests)
  # ... and the queues between its threads
  add_executable(kp_queue_tests tests/queue_tests.cpp)
  target_include_directories(kp_queue_tests PRIVATE radio)
  target_link_libraries(kp_queue_tests PRIVATE fpvdroid_dsp Threads::Threads)
  target_compile_options(kp_queue_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME queue COMMAND kp_queue_tests)
  # ... one analog watch's decoder as the radio runs it: banks in, pictures out of its threads
  add_executable(kp_analog_watch_tests tests/analog_watch_tests.cpp radio/analog_watch.cpp radio/frame_gate.cpp
                 radio/thread_placement.cpp)
  target_include_directories(kp_analog_watch_tests PRIVATE radio)
  target_link_libraries(kp_analog_watch_tests PRIVATE fpvdroid_dsp Threads::Threads)
  target_compile_options(kp_analog_watch_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(analog_watch kp_analog_watch_tests)
  # ... where the adapter's DC filter is undone on its banks
  add_executable(kp_blind_spot_repair_tests tests/blind_spot_repair_tests.cpp radio/blind_spot_repair.cpp)
  target_include_directories(kp_blind_spot_repair_tests PRIVATE radio)
  target_link_libraries(kp_blind_spot_repair_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_blind_spot_repair_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(blind_spot_repair kp_blind_spot_repair_tests)
  # ... and its two-antenna combiner, from the banks' words
  add_executable(kp_combiner_tests tests/combiner_tests.cpp radio/antenna_look.cpp radio/antenna_weights.cpp
                 radio/combine.cpp radio/analog_gain.cpp)
  target_include_directories(kp_combiner_tests PRIVATE radio)
  target_link_libraries(kp_combiner_tests PRIVATE fpvdroid_dsp wsdr_pk48)
  target_compile_options(kp_combiner_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(combiner kp_combiner_tests)
  # ... and its weights where part of the antennas' noise is shared (what the two share: tests/combiner_tests.h)
  add_executable(kp_antenna_weights_tests tests/antenna_weights_tests.cpp radio/antenna_look.cpp
                 radio/antenna_weights.cpp radio/combine.cpp)
  target_include_directories(kp_antenna_weights_tests PRIVATE radio)
  target_link_libraries(kp_antenna_weights_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_antenna_weights_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(antenna_weights kp_antenna_weights_tests)
  # the analog Auto gain's rule on level traces, through a model of the receiver's limiter
  add_executable(kp_gain_tests tests/gain_tests.cpp radio/analog_gain.cpp radio/gain_control.cpp)
  target_include_directories(kp_gain_tests PRIVATE radio)
  target_compile_options(kp_gain_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(gain kp_gain_tests)
  # the scan's rules: its plan and extra steps, what it lists, less a strong transmitter's copy, and what it watches
  # after
  add_executable(kp_scan_tests tests/scan_tests.cpp radio/pilots.cpp radio/scan.cpp radio/steps.cpp)
  target_include_directories(kp_scan_tests PRIVATE radio)
  target_link_libraries(kp_scan_tests PRIVATE fpvdroid_dsp hdz_dsp)  # (hdz_dsp: Pilot::band, band.h)
  target_compile_options(kp_scan_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME scan COMMAND kp_scan_tests)
  # the decoder's sync tracking, on a signal the test makes itself
  add_executable(kp_decoder_tests tests/decoder_tests.cpp)
  target_link_libraries(kp_decoder_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_decoder_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME decoder COMMAND kp_decoder_tests)
  # ... and the comb filter's lines in 16-bit floats against those in 32-bit (an arm64 core that has them only)
  add_executable(kp_half_lines_tests tests/half_lines_tests.cpp)
  target_link_libraries(kp_half_lines_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_half_lines_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME half_lines COMMAND kp_half_lines_tests)
  # ... and on a weak signal (what the two share: tests/decoder_tests.h)
  add_executable(kp_weak_signal_tests tests/weak_signal_tests.cpp)
  target_link_libraries(kp_weak_signal_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_weak_signal_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(weak_signal kp_weak_signal_tests)
  # ... and how soon such a one has a picture, in its place
  add_executable(kp_first_lock_tests tests/first_lock_tests.cpp)
  target_link_libraries(kp_first_lock_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_first_lock_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(first_lock kp_first_lock_tests)
  # ... and its colour reference by itself, on bursts the test makes
  add_executable(kp_burst_lock_tests tests/burst_lock_tests.cpp)
  target_link_libraries(kp_burst_lock_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_burst_lock_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(burst_lock kp_burst_lock_tests)
  # ... the cells a noisy signal's colour is drawn in, by themselves
  add_executable(kp_colour_cells_tests tests/colour_cells_tests.cpp)
  target_link_libraries(kp_colour_cells_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_colour_cells_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(colour_cells kp_colour_cells_tests)
  add_executable(kp_carrier_track_tests tests/carrier_track_tests.cpp)
  target_link_libraries(kp_carrier_track_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_carrier_track_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(carrier_track kp_carrier_track_tests)
  # ... and how evenly its lines lie
  add_executable(kp_line_clock_tests tests/line_clock_tests.cpp)
  target_link_libraries(kp_line_clock_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_line_clock_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(line_clock kp_line_clock_tests)
  # ... and with lines torn by interference (Hold torn lines), and that switch's rule by itself
  add_executable(kp_torn_lines_tests tests/torn_lines_tests.cpp)
  target_link_libraries(kp_torn_lines_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_torn_lines_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(torn_lines kp_torn_lines_tests)
  # ... and its lines made up between a field's (Smooth lines), on fields the test makes
  add_executable(kp_smooth_lines_tests tests/smooth_lines_tests.cpp)
  target_link_libraries(kp_smooth_lines_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_smooth_lines_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(smooth_lines kp_smooth_lines_tests)
  # ... and the picture's black and white points by themselves (Auto levels), on a line the test makes
  add_executable(kp_picture_levels_tests tests/picture_levels_tests.cpp)
  target_link_libraries(kp_picture_levels_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_picture_levels_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(picture_levels kp_picture_levels_tests)
  # ... and the levels a noisy signal's lines are drawn against, by themselves and through a fade of the sync tip
  add_executable(kp_noise_filter_tests tests/noise_filter_tests.cpp)
  target_link_libraries(kp_noise_filter_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_noise_filter_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(noise_filter kp_noise_filter_tests)

  add_executable(kp_drawn_levels_tests tests/drawn_levels_tests.cpp)
  target_link_libraries(kp_drawn_levels_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_drawn_levels_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(drawn_levels kp_drawn_levels_tests)
  # ... and with samples lost on the way, which the decoder is told of (FrontEnd::lost)
  add_executable(kp_lost_samples_tests tests/lost_samples_tests.cpp)
  target_include_directories(kp_lost_samples_tests PRIVATE radio)  # bank_holes.h
  target_link_libraries(kp_lost_samples_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_lost_samples_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(lost_samples kp_lost_samples_tests)
  # ... and a USB 2 link's folded stream (dsp/unfold.h)
  add_executable(kp_unfold_tests tests/unfold_tests.cpp)
  target_link_libraries(kp_unfold_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_unfold_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(unfold kp_unfold_tests)
  # ... and the comb over frames (dsp/frame_comb.h), on edges that lean as an OSD's do
  add_executable(kp_leaning_edges_tests tests/leaning_edges_tests.cpp)
  target_link_libraries(kp_leaning_edges_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_leaning_edges_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(leaning_edges kp_leaning_edges_tests)
  # the adapter's DC filter undone, on a carrier the test makes itself and puts through a model of the chip
  add_executable(kp_dc_tests tests/dc_restore_tests.cpp)
  target_link_libraries(kp_dc_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_dc_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME dc COMMAND kp_dc_tests)
  # the Spectrum tab's band picture, from sweep steps the test makes itself (on the radio's own plan); and a watch's
  # live SNR
  add_executable(kp_spectrum_tests tests/spectrum_tests.cpp radio/live_snr.cpp radio/sweep.cpp)
  target_include_directories(kp_spectrum_tests PRIVATE radio)
  target_link_libraries(kp_spectrum_tests PRIVATE fpvdroid_dsp hdz_dsp)  # (hdz_dsp: its FFT)
  target_compile_options(kp_spectrum_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME spectrum COMMAND kp_spectrum_tests)
  # the front end's demod() half and its channel filter, on carriers the test makes itself: what the discriminator
  # reads at 20 and at 40 MS/s, and a stream cut into calls of any length
  add_executable(kp_demod_tests tests/demod_tests.cpp)
  target_link_libraries(kp_demod_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_demod_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME demod COMMAND kp_demod_tests)
  # the Spectrum tab telling DJI, HDZero and other digital signals apart, from sweep steps of synthetic IQ
  add_executable(kp_digital_tests tests/digital_tests.cpp radio/sweep.cpp)
  target_include_directories(kp_digital_tests PRIVATE radio tools)
  target_link_libraries(kp_digital_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_digital_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME digital COMMAND kp_digital_tests)
  # the Spectrum tab's Wi-Fi networks, from sweep steps of synthetic IQ
  add_executable(kp_wifi_tests tests/wifi_tests.cpp radio/sweep.cpp)
  target_include_directories(kp_wifi_tests PRIVATE radio tools)
  target_link_libraries(kp_wifi_tests PRIVATE fpvdroid_dsp)
  target_compile_options(kp_wifi_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME wifi COMMAND kp_wifi_tests)
  # HDZero: kepyur's decoder on the synthetic transmitter (tools/hdz_tx.h): its carriers and picture, one antenna, two;
  # the scan's HDZero part (which channels it tries, and the try); the OSD's drawing
  add_executable(kp_hdz_tests tests/hdz_tests.cpp radio/hdz_scan.cpp radio/osd_draw.cpp)
  target_include_directories(kp_hdz_tests PRIVATE tools radio)
  target_link_libraries(kp_hdz_tests PRIVATE fpvdroid_dsp hdz_dsp)
  target_compile_options(kp_hdz_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(hdz kp_hdz_tests)
  # ... and what its front end does to the samples (what these programs share: tests/hdz_tests.h): the resampler
  # (dsp/hdz/resample.h) and the FFT (dsp/hdz/fft.h) against their definitions
  add_executable(kp_hdz_samples_tests tests/hdz_samples_tests.cpp)
  target_include_directories(kp_hdz_samples_tests PRIVATE tools)
  target_link_libraries(kp_hdz_samples_tests PRIVATE hdz_dsp)
  target_compile_options(kp_hdz_samples_tests PRIVATE -O2 -Wall -Wextra)
  kp_case_tests(hdz_samples kp_hdz_samples_tests)
  # ... and its block decoder by itself, against the block format read plainly
  add_executable(kp_hdz_blocks_tests tests/hdz_blocks_tests.cpp)
  target_include_directories(kp_hdz_blocks_tests PRIVATE tools)
  target_link_libraries(kp_hdz_blocks_tests PRIVATE hdz_dsp)
  target_compile_options(kp_hdz_blocks_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME hdz_blocks COMMAND kp_hdz_blocks_tests)
  # ... and its blocks received badly, hidden
  add_executable(kp_hdz_hide_tests tests/hdz_hide_tests.cpp)
  target_include_directories(kp_hdz_hide_tests PRIVATE tools)
  target_link_libraries(kp_hdz_hide_tests PRIVATE hdz_dsp)
  target_compile_options(kp_hdz_hide_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME hdz_hide COMMAND kp_hdz_hide_tests)
  # ... and the rules its front end goes by, each by itself on numbers: a symbol's kind (dsp/hdz/symbol_kind.h), the
  # mode the frames and the VTX's status say (dsp/hdz/mode.h)
  add_executable(kp_hdz_rules_tests tests/hdz_rules_tests.cpp)
  target_include_directories(kp_hdz_rules_tests PRIVATE tools)
  target_link_libraries(kp_hdz_rules_tests PRIVATE hdz_dsp)
  target_compile_options(kp_hdz_rules_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME hdz_rules COMMAND kp_hdz_rules_tests)
  # ... and what it reads off a symbol's carriers: two antennas' noise and weights (dsp/hdz/mrc.h), the known symbols
  # (dsp/hdz/sequences.h)
  add_executable(kp_hdz_link_tests tests/hdz_link_tests.cpp)
  target_include_directories(kp_hdz_link_tests PRIVATE tools)
  target_link_libraries(kp_hdz_link_tests PRIVATE hdz_dsp)
  target_compile_options(kp_hdz_link_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME hdz_link COMMAND kp_hdz_link_tests)
  if(FPVDROID_RADIO)
    # ... and one HDZero watch's decoder as the radio runs it (radio/hdz_watch.h): the adapter's banks in, pictures
    # out of its threads. With the radio: it reads the adapter's words (wifi-sdr)
    add_executable(kp_hdz_watch_tests tests/hdz_watch_tests.cpp radio/hdz_watch.cpp radio/osd_draw.cpp
                   radio/thread_placement.cpp)
    target_include_directories(kp_hdz_watch_tests PRIVATE tools radio)
    target_link_libraries(kp_hdz_watch_tests PRIVATE fpvdroid_dsp hdz_dsp wsdrcore Threads::Threads)
    target_compile_options(kp_hdz_watch_tests PRIVATE -O2 -Wall -Wextra)
    add_test(NAME hdz_watch COMMAND kp_hdz_watch_tests)
    # One entry, its watches one after another (each has the radio's threads, at the adapter's pace), and so the
    # longest by half: about 30 s. ctest -j begins with it, in a build folder where it has not timed the tests yet too
    # (there it begins them in this file's order, and all of them would wait on this one for 10 s more)
    set_tests_properties(hdz_watch PROPERTIES COST 30)
  endif()
  # where the radio's threads run: the cores a thread can be kept on, by name (radio/thread_placement.h), and the core that
  # serves the USB's interrupts (radio/usb_core.h)
  add_executable(kp_placement_tests tests/placement_tests.cpp radio/thread_placement.cpp radio/usb_core.cpp)
  target_include_directories(kp_placement_tests PRIVATE radio)
  target_link_libraries(kp_placement_tests PRIVATE fpvdroid_dsp Threads::Threads)
  target_compile_options(kp_placement_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME placement COMMAND kp_placement_tests)
  if(FPVDROID_RADIO)
    # the Radio taking up its modes, and its stream test, with a receiver of the test's own (its object supplies every
    # wsdr::Receiver symbol, as kp_sim's does)
    add_executable(kp_radio_modes_tests tests/radio_modes_tests.cpp)
    target_link_libraries(kp_radio_modes_tests PRIVATE fpvdroid_radio Threads::Threads)
    target_compile_options(kp_radio_modes_tests PRIVATE -O2 -Wall -Wextra)
    kp_case_tests(radio_modes kp_radio_modes_tests)
    # the framing of the adapter's stream (wifi-sdr's BankAssembler, stream88xx.h), fed the transfers a phone's
    # stream was made of: what costs a bank, what still ends the run, and that no wrong bank comes out; and when the
    # banks were sampled (radio/bank_clock.h)
    add_executable(kp_stream_tests tests/stream_tests.cpp)
    target_include_directories(kp_stream_tests PRIVATE radio)
    target_link_libraries(kp_stream_tests PRIVATE wsdrcore)
    target_compile_options(kp_stream_tests PRIVATE -O2 -Wall -Wextra)
    add_test(NAME stream COMMAND kp_stream_tests)
    # every adapter of the app's USB filter (res/xml/device_filter.xml) is one wifi-sdr's open takes (kUsbAliases)
    add_executable(kp_adapter_ids_tests tests/adapter_ids_tests.cpp)
    target_link_libraries(kp_adapter_ids_tests PRIVATE wsdrcore)
    target_compile_definitions(kp_adapter_ids_tests PRIVATE
                               FPVDROID_DEVICE_FILTER="${FPVDROID_ROOT}/android/app/src/main/res/xml/device_filter.xml")
    target_compile_options(kp_adapter_ids_tests PRIVATE -O2 -Wall -Wextra)
    add_test(NAME adapter_ids COMMAND kp_adapter_ids_tests)
  endif()
  # the fallback from 40 to 20 MS/s on lost blocks, which lets one spell pass (radio/fallback_policy.h), on the losses of
  # the phones' own watches
  add_executable(kp_fallback_tests tests/fallback_tests.cpp radio/fallback_policy.cpp)
  target_include_directories(kp_fallback_tests PRIVATE radio)
  target_link_libraries(kp_fallback_tests PRIVATE fpvdroid_dsp Threads::Threads)
  target_compile_options(kp_fallback_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME fallback COMMAND kp_fallback_tests)
  # the screen's rules that need no GL: the rows it takes of the picture (render/handover.h), and the picture's delay
  # (render/latency.h)
  add_executable(kp_screen_tests tests/screen_tests.cpp render/latency.cpp)
  target_include_directories(kp_screen_tests PRIVATE render dsp)
  target_link_libraries(kp_screen_tests PRIVATE Threads::Threads)
  target_compile_options(kp_screen_tests PRIVATE -O2 -Wall -Wextra)
  add_test(NAME screen COMMAND kp_screen_tests)
  if(KP_GLES_FOUND)
    add_executable(kp_dvr_share_tests tests/dvr_share_tests.cpp)
    target_link_libraries(kp_dvr_share_tests PRIVATE fpvdroid_render)
    add_test(NAME dvr_share COMMAND kp_dvr_share_tests)
    set_tests_properties(dvr_share PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
    add_executable(kp_dvr_resample_tests tests/dvr_resample_tests.cpp)
    target_link_libraries(kp_dvr_resample_tests PRIVATE fpvdroid_render)
    add_test(NAME dvr_resample COMMAND kp_dvr_resample_tests)
    set_tests_properties(dvr_resample PROPERTIES ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
  endif()
endif()

# ---- Android JNI ----
if(ANDROID)
  add_library(fpvdroid SHARED jni/fpvdroid_jni.cpp jni/dvr.cpp)
  target_link_libraries(fpvdroid PRIVATE fpvdroid_radio fpvdroid_render android log)
  target_compile_options(fpvdroid PRIVATE -O2 -Wall)
endif()
