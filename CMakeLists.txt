cmake_minimum_required(VERSION 3.20)

project(ClinicNetworkGuard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CLINIC_NETWORK_GUARD_VERSION "0.1.0-dev" CACHE STRING
    "Version reported by Clinic Network Guard")

add_executable(ClinicNetworkGuard
    src/main.cpp
    src/crypto.cpp
    src/config.cpp
    src/logger.cpp
    src/network_monitor.cpp
    src/process_monitor.cpp
    src/updater.cpp
    src/telegram.cpp
)

target_include_directories(ClinicNetworkGuard PRIVATE include)

target_compile_definitions(ClinicNetworkGuard PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    CLINIC_NETWORK_GUARD_VERSION=L\"${CLINIC_NETWORK_GUARD_VERSION}\"
)

if(MSVC)
    target_compile_options(ClinicNetworkGuard PRIVATE /W4 /permissive-)
endif()

target_link_libraries(ClinicNetworkGuard PRIVATE
    iphlpapi
    ws2_32
    ole32
    shell32
    winhttp
    crypt32
    bcrypt
    advapi32
)

add_executable(ClinicNetworkGuardUpdater
    src/updater_main.cpp
)

target_compile_definitions(ClinicNetworkGuardUpdater PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
)

if(MSVC)
    target_compile_options(ClinicNetworkGuardUpdater PRIVATE /W4 /permissive-)
endif()

target_link_libraries(ClinicNetworkGuardUpdater PRIVATE advapi32)
