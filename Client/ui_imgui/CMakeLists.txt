# ---------------------------------------------------------------------------
# Client/ui_imgui/CMakeLists.txt
# Builds byda_client_gui: the Windows Dear ImGui front-end (Win32 + Direct3D 11).
# Dear ImGui is fetched at configure time with FetchContent (tag v1.90.4).
#
# Standalone:
#   cmake -S Client/ui_imgui -B build-gui -G "Visual Studio 17 2022" -A x64
#   cmake --build build-gui --config Release
# Or simply add_subdirectory(Client/ui_imgui) from a parent project.
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(byda_client_gui LANGUAGES CXX)
endif()

if(NOT WIN32)
    message(STATUS "byda_client_gui: skipped (Windows-only target).")
    return()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BYDA_STATIC_CRT "Link the static MSVC runtime (/MT) for a single-file exe" ON)

# ---------------------------------------------------------------------------
# 1) Dear ImGui v1.90.4
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.90.4
    GIT_SHALLOW    TRUE
)
# The imgui repository ships no CMakeLists.txt, so MakeAvailable only downloads it.
FetchContent_MakeAvailable(imgui)

if(NOT TARGET byda_imgui)
    add_library(byda_imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    )
    target_include_directories(byda_imgui PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
    )
    target_compile_features(byda_imgui PUBLIC cxx_std_17)
    # gdi32 -> GetDeviceCaps(), dwmapi -> DWM composition query (both used by imgui_impl_win32.cpp)
    target_link_libraries(byda_imgui PUBLIC d3d11 dxgi d3dcompiler dwmapi gdi32)
    if(MSVC)
        target_compile_options(byda_imgui PRIVATE /utf-8 /W3)
    endif()
endif()

# ---------------------------------------------------------------------------
# 2) The GUI executable
# ---------------------------------------------------------------------------
add_executable(byda_client_gui WIN32
    main.cpp
    AppWindow.cpp
    FileDialog.cpp
)

target_include_directories(byda_client_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}                 # AppWindow.hpp / FileDialog.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/..              # core/transfer/TransferClient.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../core         # transfer/TransferClient.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../Common/include
)

# The transfer core is normally provided as a library target by the parent
# project; when this directory is configured standalone we compile it in place.
if(TARGET byda_client_core)
    target_link_libraries(byda_client_gui PRIVATE byda_client_core)
else()
    file(GLOB_RECURSE BYDA_CORE_SOURCES CONFIGURE_DEPENDS
         "${CMAKE_CURRENT_SOURCE_DIR}/../core/*.cpp")
    if(BYDA_CORE_SOURCES)
        target_sources(byda_client_gui PRIVATE ${BYDA_CORE_SOURCES})
    else()
        message(WARNING "byda_client_gui: no Client/core sources and no byda_client_core "
                        "target found; the link step will fail.")
    endif()
endif()

target_link_libraries(byda_client_gui PRIVATE
    byda_imgui
    d3d11 dxgi d3dcompiler       # Direct3D 11 backend
    ole32 oleaut32 uuid shell32  # IFileOpenDialog / IFileSaveDialog (COM)
    ws2_32                       # Winsock, used by the transfer core
)

target_compile_definitions(byda_client_gui PRIVATE
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(byda_client_gui PRIVATE /W4 /permissive- /utf-8 /MP)
    if(BYDA_STATIC_CRT)
        set_property(TARGET byda_client_gui PROPERTY
                     MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        set_property(TARGET byda_imgui PROPERTY
                     MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endif()

set_target_properties(byda_client_gui PROPERTIES OUTPUT_NAME "byda_client")
