cmake_minimum_required(VERSION 3.24)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(antigravity_redirector_native LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>")

add_library(redirector_common STATIC
    src/common.cpp
)
target_include_directories(redirector_common PUBLIC include)
target_link_libraries(redirector_common PUBLIC iphlpapi ws2_32 shell32 advapi32)

add_executable(antigravity-redirector-windivert-native
    src/backend.cpp
)
target_link_libraries(antigravity-redirector-windivert-native PRIVATE redirector_common)

add_executable(antigravity-redirector-tray-native WIN32
    src/tray.cpp
    resources/tray.rc
)
target_link_libraries(antigravity-redirector-tray-native PRIVATE redirector_common user32 gdi32 comctl32 shell32 advapi32)
if(MSVC)
    target_link_options(antigravity-redirector-tray-native PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
