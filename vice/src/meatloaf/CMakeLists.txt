# The Meatloaf library for VICE. Until library.cpp is there this builds its
# clock and tasks, and their tests:
#   cmake -S vice/src/meatloaf -B /tmp/build-ml && cmake --build /tmp/build-ml
#   ctest --test-dir /tmp/build-ml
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

# Files that use std::mutex need this: see port/include/ml_std_mutex.h.
if(MSVC)
    set(ML_STD_MUTEX "/FI${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_std_mutex.h")
else()
    set(ML_STD_MUTEX "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/port/include/ml_std_mutex.h")
endif()

include(CTest)
if(BUILD_TESTING)
    add_library(shared_code STATIC tests/native/shared_code.cpp)
    target_compile_options(shared_code PRIVATE "${ML_STD_MUTEX}")
    target_link_libraries(shared_code PUBLIC meatloaf_port)

    add_executable(test_clock_tasks tests/native/test_clock_tasks.cpp)
    target_link_libraries(test_clock_tasks PRIVATE shared_code meatloaf_port)
    if(NOT MSVC)
        target_compile_options(test_clock_tasks PRIVATE -Wall -Wextra)
    endif()

    # One ctest per TEST() in the file.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tests/native/test_clock_tasks.cpp)
    file(STRINGS tests/native/test_clock_tasks.cpp lines REGEX "^TEST\\(")
    foreach(line IN LISTS lines)
        string(REGEX REPLACE "^TEST\\(([a-z0-9_]+)\\).*" "\\1" name "${line}")
        if(NOT (WIN32 AND name STREQUAL "wait_for_a_socket"))
            add_test(NAME ${name} COMMAND test_clock_tasks ${name})
            set_tests_properties(${name} PROPERTIES TIMEOUT 60)
        endif()
    endforeach()
endif()
