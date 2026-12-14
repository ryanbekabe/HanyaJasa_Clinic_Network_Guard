cmake_minimum_required(VERSION 3.20)

project(ClinicNetworkGuard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(ClinicNetworkGuard
    src/main.cpp
    src/config.cpp
    src/logger.cpp
    src/network_monitor.cpp
)

target_include_directories(ClinicNetworkGuard PRIVATE include)

target_compile_definitions(ClinicNetworkGuard PRIVATE UNICODE _UNICODE)

if(MSVC)
    target_compile_options(ClinicNetworkGuard PRIVATE /W4 /permissive-)
endif()

target_link_libraries(ClinicNetworkGuard PRIVATE iphlpapi ws2_32 ole32 shell32)
