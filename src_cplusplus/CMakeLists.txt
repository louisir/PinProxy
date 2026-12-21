cmake_minimum_required(VERSION 3.24)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(PinProxy LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>")

add_library(pinproxy_common STATIC src/common.cpp src/transport.cpp)
target_include_directories(pinproxy_common PUBLIC include)
target_link_libraries(pinproxy_common PUBLIC iphlpapi ws2_32 shell32 advapi32)

add_executable(PinProxy.WinDivert
    src/backend.cpp
    resources/app.rc
)
target_include_directories(PinProxy.WinDivert PRIVATE ../assets)
target_compile_definitions(PinProxy.WinDivert PRIVATE PINPROXY_BACKEND)
target_link_libraries(PinProxy.WinDivert PRIVATE pinproxy_common)

add_executable(PinProxy WIN32
    src/tray.cpp
    src/dialogs.cpp
    resources/app.rc
    resources/tray.rc
)
target_include_directories(PinProxy PRIVATE ../assets)
target_link_libraries(PinProxy PRIVATE pinproxy_common user32 gdi32 comctl32 shell32 advapi32)
if(MSVC)
    target_link_options(PinProxy PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()

enable_testing()
add_executable(PinProxy.SelectionTests tests/selection_tests.cpp)
target_link_libraries(PinProxy.SelectionTests PRIVATE pinproxy_common)
add_test(NAME Selection COMMAND PinProxy.SelectionTests)
add_executable(PinProxy.BackendTests tests/backend_tests.cpp)
target_link_libraries(PinProxy.BackendTests PRIVATE pinproxy_common)
add_test(NAME Backend COMMAND PinProxy.BackendTests)
add_executable(PinProxy.LoopbackTests tests/loopback_tests.cpp)
target_link_libraries(PinProxy.LoopbackTests PRIVATE pinproxy_common)
foreach(client IN ITEMS SelectedA SelectedB Unselected)
    add_custom_command(TARGET PinProxy.LoopbackTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:PinProxy.LoopbackTests>"
            "$<TARGET_FILE_DIR:PinProxy.LoopbackTests>/PinProxy.Test.${client}.exe"
        VERBATIM)
endforeach()
add_test(NAME Loopback COMMAND PinProxy.LoopbackTests)
set_tests_properties(Selection Backend Loopback PROPERTIES TIMEOUT 30)

# Only the isolated Windows integration job uses this client. Never package it.
add_executable(PinProxy.TestClient EXCLUDE_FROM_ALL tests/driver_client.cpp)
target_link_libraries(PinProxy.TestClient PRIVATE pinproxy_common)
