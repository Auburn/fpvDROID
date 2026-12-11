# cmake -DPROGRAM=<a test program with named cases: tests/cases.h> -DCASES=<names, with commas between>
#       -P check_cases.cmake
# Fails unless the names are the program's own (--list), in its order. They are the ones CMake read out of the
# program's source for ctest's entries (CMakeLists.txt, kp_case_tests): those are then every case, and nothing else.
cmake_minimum_required(VERSION 3.22)
execute_process(COMMAND ${PROGRAM} --list OUTPUT_VARIABLE listed RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "${PROGRAM} --list: ${result}")
endif()
string(STRIP "${listed}" listed)
string(REPLACE "\n" ";" listed "${listed}")
string(REPLACE "," ";" read "${CASES}")
if(NOT "${listed}" STREQUAL "${read}")
  set(no_entry ${listed})
  set(no_case ${read})
  list(REMOVE_ITEM no_entry ${read} "")
  list(REMOVE_ITEM no_case ${listed} "")
  message(FATAL_ERROR "ctest's entries are not the program's cases. Cases without an entry: [${no_entry}]; entries "
                      "without a case: [${no_case}] (neither: the same names in another order). The entries are "
                      "the KP_CASE(...) of the program's source, wherever they stand: one for each case, and none "
                      "in a comment.")
endif()
