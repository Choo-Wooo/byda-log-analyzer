cmake_minimum_required(VERSION 3.16)
project(byda_log_system LANGUAGES CXX VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(BYDA_BUILD_TESTS "Build offline test harnesses" ON)
option(BYDA_BUILD_GUI   "Build the Dear ImGui client (Windows only)" ON)

if(MSVC)
    add_compile_options(/W4 /permissive-)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(byda_common INTERFACE)
target_include_directories(byda_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/Common/include)

# ---------------------------------------------------------------- server (Linux)
if(UNIX)
    find_package(Threads REQUIRED)

    find_path(SQLITE3_INCLUDE_DIR sqlite3.h)
    find_library(SQLITE3_LIBRARY NAMES sqlite3)
    if(NOT SQLITE3_INCLUDE_DIR OR NOT SQLITE3_LIBRARY)
        message(FATAL_ERROR "libsqlite3-dev not found. Install it: sudo apt install libsqlite3-dev")
    endif()

    add_library(byda_core STATIC
        Server/src/parse/LogParser.cpp
        Server/src/parse/StatsCollector.cpp
        Server/src/db/StatsRepository.cpp
        Server/src/util/Logger.cpp
        Server/src/net/SocketIo.cpp
        Server/src/net/TcpListener.cpp
        Server/src/net/Session.cpp
    )
    target_include_directories(byda_core PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/Server/src
        ${SQLITE3_INCLUDE_DIR}
    )
    target_link_libraries(byda_core PUBLIC byda_common ${SQLITE3_LIBRARY} Threads::Threads)

    add_executable(byda_server Server/src/main.cpp)
    target_link_libraries(byda_server PRIVATE byda_core)

    if(BYDA_BUILD_TESTS)
        add_executable(byda_analyze Server/tests/analyze_main.cpp)
        target_link_libraries(byda_analyze PRIVATE byda_core)

        add_executable(byda_dbtest Server/tests/db_main.cpp)
        target_link_libraries(byda_dbtest PRIVATE byda_core)

        add_executable(byda_parser_test Server/tests/parser_test.cpp)
        target_link_libraries(byda_parser_test PRIVATE byda_core)

        enable_testing()
        add_test(NAME parser_unit COMMAND byda_parser_test)
    endif()
endif()

# ---------------------------------------------------------------- client core (portable)
add_library(byda_client_core STATIC
    Client/core/net/Socket.cpp
    Client/core/transfer/TransferState.cpp
    Client/core/transfer/TransferClient.cpp
    Client/core/transfer/ConnectionTester.cpp
)
target_include_directories(byda_client_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Client/core)
target_link_libraries(byda_client_core PUBLIC byda_common)

if(WIN32)
    target_link_libraries(byda_client_core PUBLIC ws2_32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(byda_client_core PUBLIC Threads::Threads)
endif()

add_executable(byda_client_cli Client/cli/main.cpp)
target_link_libraries(byda_client_cli PRIVATE byda_client_core)

# ---------------------------------------------------------------- GUI (Windows only)
if(WIN32 AND BYDA_BUILD_GUI AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/Client/ui_imgui/CMakeLists.txt)
    add_subdirectory(Client/ui_imgui)
endif()

message(STATUS "byda: build type      = ${CMAKE_BUILD_TYPE}")
message(STATUS "byda: C++ standard    = ${CMAKE_CXX_STANDARD}")
