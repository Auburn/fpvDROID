# The radio's sources, for the app and the desktop tools (../CMakeLists.txt) and for the web version
# (../../web/CMakeLists.txt): the one list there is.
set(FPVDROID_RADIO_SOURCES)
foreach(f radio radio_hdz radio_status radio_watch analog_gain analog_watch antenna_look antenna_weights
          blind_spot_repair combine fallback_policy frame_gate gain_control hdz_scan hdz_watch live_snr osd_draw pilots
          recording scan steps stream_test sweep thread_placement usb_core)
  list(APPEND FPVDROID_RADIO_SOURCES ${CMAKE_CURRENT_LIST_DIR}/${f}.cpp)
endforeach()
