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