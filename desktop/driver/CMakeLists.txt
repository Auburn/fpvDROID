# Windows: the adapter's driver. fpvdroid_driver.exe is a program by itself, the only part that runs with an
# administrator's rights; desk_driver is the same code for the app, which lists the adapters with it, and for the tests.
enable_language(RC)
set(DRIVER_SOURCES devices.cpp package.cpp install.cpp)
set(DRIVER_LIBS setupapi cfgmgr32 newdev crypt32 wintrust bcrypt ncrypt iphlpapi advapi32 ole32 shell32)

add_library(desk_driver STATIC ${DRIVER_SOURCES})
target_include_directories(desk_driver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(desk_driver PRIVATE -O2 -Wall -Wextra)
target_link_libraries(desk_driver PUBLIC ${DRIVER_LIBS})

add_executable(fpvdroid_driver main.cpp ${DRIVER_SOURCES} fpvdroid_driver.rc)
set_property(SOURCE fpvdroid_driver.rc APPEND PROPERTY OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fpvdroid_winusb.inf)
target_include_directories(fpvdroid_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(fpvdroid_driver PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2 -Wall -Wextra>)
target_link_libraries(fpvdroid_driver PRIVATE ${DRIVER_LIBS})
# Its manifest has Windows ask for an administrator's leave at every start. And as it then runs with those rights from a
# folder that may be the user's own, no DLL is looked for there: neither those it names nor what Windows' own load in
# turn. The first thing it does is to say so (main.cpp), and none but kernel32 may be loaded before that: each of the
# others waits until something of it is called, and the C++ library is in the program.
set_target_properties(fpvdroid_driver PROPERTIES
  MSVC_RUNTIME_LIBRARY MultiThreaded RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
target_link_options(fpvdroid_driver PRIVATE -municode "LINKER:/MANIFESTUAC:level='requireAdministrator'")
foreach(lib ${DRIVER_LIBS})
  target_link_options(fpvdroid_driver PRIVATE "LINKER:/DELAYLOAD:${lib}.dll")
endforeach()
target_link_libraries(fpvdroid_driver PRIVATE delayimp)
