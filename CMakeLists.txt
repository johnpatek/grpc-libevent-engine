# Copyright (C) 2026 John R Patek Sr
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

cmake_minimum_required(VERSION 3.20)

if(NOT VCPKG_ROOT)
    set(VCPKG_ROOT $ENV{VCPKG_ROOT})
    if(NOT VCPKG_ROOT)
        message(FATAL_ERROR "VCPKG_ROOT environment variable is not set. Please set it to the root of your vcpkg installation.")
    endif()
endif()

set(CMAKE_TOOLCHAIN_FILE "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")

project(grpc-libevent-engine)

find_package(c-ares CONFIG REQUIRED)
find_package(gRPC CONFIG REQUIRED)
find_package(Libevent CONFIG REQUIRED)
find_package(Protobuf CONFIG REQUIRED)

add_library(
    event_grpc
    STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/libevent_engine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/timer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/listener.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/endpoint.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/dnsresolver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/channel.cpp)
target_include_directories(
    event_grpc 
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} 
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(event_grpc PUBLIC gRPC::grpc libevent::core libevent::extra libevent::pthreads PRIVATE c-ares::cares)

add_subdirectory(example)