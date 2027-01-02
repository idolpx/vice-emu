# The Meatloaf library for VICE, and its native tests:
#   git submodule update --init vice/src/meatloaf/firmware
#   cmake -S vice/src/meatloaf -B /tmp/build-ml && cmake --build /tmp/build-ml
#   ctest --test-dir /tmp/build-ml
# Without the firmware only the clock and tasks are built and tested.
# With -DMEATLOAF_SANITIZE=address,undefined memory errors are found too.

cmake_minimum_required(VERSION 3.16)
project(meatloaf_vice CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

set(MEATLOAF_SANITIZE "" CACHE STRING "Sanitizers for GCC and Clang")
if(MEATLOAF_SANITIZE)
    add_compile_options(-fsanitize=${MEATLOAF_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${MEATLOAF_SANITIZE})
endif()

find_package(Threads REQUIRED)

add_library(meatloaf_port STATIC port/clock.cpp port/tasks.cpp)
target_include_directories(meatloaf_port PUBLIC port port/include .)
target_include_directories(meatloaf_port SYSTEM PRIVATE third_party)
target_link_libraries(meatloaf_port PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(meatloaf_port PUBLIC ws2_32)
endif()
if(NOT MSVC)
    target_compile_options(meatloaf_port PRIVATE -Wall -Wextra)
endif()

# ML_STD_MUTEX is for files that use std::mutex, ML_DEBUG for those that include
# the firmware's debug.h: see these two in port/include.
if(MSVC)
    set(ML_STD_MUTEX "/FI${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_std_mutex.h")
    set(ML_DEBUG "/FI${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_debug.h")
else()
    set(ML_STD_MUTEX "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_std_mutex.h")
    set(ML_DEBUG -include ${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_debug.h)
endif()

# ---- the library ----

set(FIRMWARE ${CMAKE_CURRENT_SOURCE_DIR}/firmware)
if(EXISTS ${FIRMWARE}/lib/bus/iec/IECBusHandler.cpp)
    # iec.cpp joins the bus to the devices of a board. devices.cpp does that here.
    file(GLOB BUS_SOURCES CONFIGURE_DEPENDS
         ${FIRMWARE}/lib/bus/iec/*.cpp ${FIRMWARE}/lib/bus/iec/protocol/*.cpp)
    list(REMOVE_ITEM BUS_SOURCES ${FIRMWARE}/lib/bus/iec/iec.cpp)

    # The console commands "iec ...", and PETSCII for "iec send".
    set(COMMAND_SOURCES
        ${FIRMWARE}/lib/console/Commands/IECBusCommands.cpp
        ${FIRMWARE}/lib/console/dos_encode.cpp
        ${FIRMWARE}/lib/utils/string_utils.cpp
        ${FIRMWARE}/lib/utils/U8Char.cpp
        ${FIRMWARE}/lib/utils/punycode.cpp)
    # TEST_NATIVE: without the functions that need mbedTLS.
    set_source_files_properties(${FIRMWARE}/lib/utils/string_utils.cpp PROPERTIES
        COMPILE_DEFINITIONS TEST_NATIVE COMPILE_OPTIONS "${ML_DEBUG}")

    add_library(meatloaf_firmware STATIC ${BUS_SOURCES} ${COMMAND_SOURCES})
    target_compile_definitions(meatloaf_firmware PUBLIC MEATLOAF_VICE ESP_PLATFORM EXTRA_FASTLOADERS)
    target_compile_options(meatloaf_firmware PUBLIC "${ML_STD_MUTEX}")
    target_include_directories(meatloaf_firmware SYSTEM PUBLIC
        ${FIRMWARE}/lib ${FIRMWARE}/lib/bus ${FIRMWARE}/lib/bus/iec)
    target_include_directories(meatloaf_firmware SYSTEM PRIVATE ${FIRMWARE}/lib/utils)
    target_link_libraries(meatloaf_firmware PUBLIC meatloaf_port)
    target_compile_options(meatloaf_firmware PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)

    add_library(meatloaf SHARED port/library.cpp port/devices.cpp port/shell.cpp port/tcp_console.cpp)
    target_include_directories(meatloaf SYSTEM PRIVATE ${FIRMWARE}/include)
    target_link_libraries(meatloaf PRIVATE meatloaf_firmware)
    if(NOT MSVC)
        target_compile_options(meatloaf PRIVATE -Wall -Wextra)
    endif()
    # VICE looks for libmeatloaf with every compiler.
    set_target_properties(meatloaf PROPERTIES PREFIX lib)
    # Only the ml_* functions may be seen: VICE has names of its own.
    if(WIN32)
        file(STRINGS ml_vice_api.h lines REGEX "^[a-z].* ml_[a-z_]+\\(.*;")
        set(exports "EXPORTS\n")
        foreach(line IN LISTS lines)
            string(REGEX REPLACE ".* (ml_[a-z_]+)\\(.*" "\\1" name "${line}")
            string(APPEND exports "    ${name}\n")
        endforeach()
        file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/meatloaf.def "${exports}")
        target_sources(meatloaf PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/meatloaf.def)
        if(MINGW)   # or VICE would need the DLLs of the compiler, too
            target_link_options(meatloaf PRIVATE -static)
        endif()
    elseif(APPLE)
        target_link_options(meatloaf PRIVATE "LINKER:-exported_symbol,_ml_*")
    elseif(UNIX)
        target_link_options(meatloaf PRIVATE
            "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/port/library.map")
        if(NOT MEATLOAF_SANITIZE)   # Clang leaves the sanitizer to the program
            target_link_options(meatloaf PRIVATE "LINKER:--no-undefined")
        endif()
        set_target_properties(meatloaf PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/port/library.map)
    endif()
else()
    message(STATUS "No firmware (git submodule update --init): the library is not built")
endif()

# ---- tests ----

include(CTest)
if(BUILD_TESTING)
    add_library(shared_code STATIC tests/native/shared_code.cpp)
    target_compile_options(shared_code PRIVATE "${ML_STD_MUTEX}")
    target_link_libraries(shared_code PUBLIC meatloaf_port)

    # One ctest per TEST() in the file.
    function(native_test file)
        add_executable(${file} tests/native/${file}.cpp)
        target_link_libraries(${file} PRIVATE ${ARGN})
        if(NOT MSVC)
            target_compile_options(${file} PRIVATE -Wall -Wextra)
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tests/native/${file}.cpp)
        file(STRINGS tests/native/${file}.cpp lines REGEX "^TEST\\(")
        foreach(line IN LISTS lines)
            string(REGEX REPLACE "^TEST\\(([a-z0-9_]+)\\).*" "\\1" name "${line}")
            if(NOT (WIN32 AND name STREQUAL "wait_for_a_socket"))
                add_test(NAME ${name} COMMAND ${file} ${name})
                set_tests_properties(${name} PROPERTIES TIMEOUT 60)
            endif()
        endforeach()
    endfunction()

    native_test(test_clock_tasks shared_code meatloaf_port)
    if(TARGET meatloaf_firmware)
        native_test(test_bus_task meatloaf_firmware)
        target_sources(test_bus_task PRIVATE port/devices.cpp port/shell.cpp)
        native_test(test_library meatloaf_firmware)
        target_sources(test_library PRIVATE port/library.cpp port/devices.cpp port/shell.cpp port/tcp_console.cpp)
        target_include_directories(test_library SYSTEM PRIVATE ${FIRMWARE}/include)
    endif()
endif()
