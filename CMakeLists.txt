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

# Sanitizer builds are part of the quality gate, not an afterthought:
#   cmake -B build-asan -DBYDA_SANITIZER=address  (address|undefined|thread|none)
set(BYDA_SANITIZER "none" CACHE STRING "Enable a sanitizer: none|address|undefined|thread")
set_property(CACHE BYDA_SANITIZER PROPERTY STRINGS none address undefined thread)

if(NOT BYDA_SANITIZER STREQUAL "none")
    if(MSVC)
        message(WARNING "BYDA_SANITIZER is only supported with GCC/Clang")
    else()
        if(BYDA_SANITIZER STREQUAL "address")
            set(BYDA_SAN_FLAGS -fsanitize=address -fsanitize=undefined -fno-omit-frame-pointer)
        elseif(BYDA_SANITIZER STREQUAL "undefined")
            set(BYDA_SAN_FLAGS -fsanitize=undefined -fno-omit-frame-pointer)
        elseif(BYDA_SANITIZER STREQUAL "thread")
            set(BYDA_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
        else()
            message(FATAL_ERROR "unknown BYDA_SANITIZER: ${BYDA_SANITIZER}")
        endif()
        add_compile_options(${BYDA_SAN_FLAGS} -g)
        add_link_options(${BYDA_SAN_FLAGS})
        message(STATUS "byda: sanitizer      = ${BYDA_SANITIZER}")
    endif()
endif()

if(MSVC)
    add_compile_options(/W4 /permissive-)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    # Every MSVC target must agree on the CRT. byda_client_core is linked into both
    # byda_client_cli and byda_client_gui, so selecting /MT on the GUI alone leaves
    # the core at /MD and the link fails with LNK1169 (multiply defined symbols).
    # Declared here, before any target exists, so the choice is project-wide.
    option(BYDA_STATIC_CRT "Link the static MSVC runtime (/MT) for a single-file exe" ON)
    if(BYDA_STATIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Shared protocol headers are consumed as <byda/Protocol.hpp> through this
# interface target, so no source file needs a "../../../Common/..." path.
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

        add_executable(byda_splitter_test Server/tests/tdd_splitter_test.cpp)
        target_link_libraries(byda_splitter_test PRIVATE byda_core)

        add_executable(byda_concurrency_test Server/tests/tdd_concurrency_test.cpp)
        target_link_libraries(byda_concurrency_test PRIVATE byda_core)

        add_executable(byda_session_test Server/tests/tdd_session_test.cpp)
        target_link_libraries(byda_session_test PRIVATE byda_core)

        enable_testing()
        add_test(NAME parser_unit       COMMAND byda_parser_test)
        add_test(NAME splitter_unit     COMMAND byda_splitter_test)
        add_test(NAME concurrency_unit  COMMAND byda_concurrency_test)
        add_test(NAME session_protocol  COMMAND byda_session_test)
        set_tests_properties(session_protocol PROPERTIES TIMEOUT 120)
        set_tests_properties(concurrency_unit PROPERTIES TIMEOUT 120)

        # End-to-end: real server process + real CLI client + cancellation path.
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/integration_test.sh)
            # A sanitized process pays a large fixed memory cost, so the RSS budget
            # assertion is relaxed there instead of being silently dropped.
            set(BYDA_RSS_BUDGET_KB 51200)
            if(NOT BYDA_SANITIZER STREQUAL "none")
                set(BYDA_RSS_BUDGET_KB 2000000)
            endif()
            add_test(NAME integration_e2e
                     COMMAND ${CMAKE_COMMAND} -E env
                             BYDA_BIN_DIR=$<TARGET_FILE_DIR:byda_server>
                             BYDA_RSS_BUDGET_KB=${BYDA_RSS_BUDGET_KB}
                             bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/integration_test.sh)
            set_tests_properties(integration_e2e PROPERTIES TIMEOUT 300)
        endif()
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
