cmake_minimum_required(VERSION 3.20)

project(ZeroFrame
    VERSION 1.0.0
    DESCRIPTION "Zero-latency Windows 10/11 live wallpaper service, GPU pre-warming engine, and Direct2D GUI"
    LANGUAGES CXX
)

if(NOT WIN32)
    message(FATAL_ERROR "ZeroFrame targets Windows 10/11 exclusively.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

set(ZEROFRAME_COMPILE_DEFS
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    NTDDI_VERSION=0x0A00000B
)

# ------------------------------------------------------------------------------
# 1. ZeroFrameSvc.exe - Lightweight Windows Service (CONSOLE subsystem, <2MB RAM)
# ------------------------------------------------------------------------------
add_executable(ZeroFrameSvc
    src/service/service_main.cpp
    src/common/win_helpers.h
)

target_include_directories(ZeroFrameSvc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(ZeroFrameSvc PRIVATE ${ZEROFRAME_COMPILE_DEFS})

target_link_libraries(ZeroFrameSvc PRIVATE
    wtsapi32.lib
    advapi32.lib
    userenv.lib
    user32.lib
    ole32.lib
    oleaut32.lib
)

# ------------------------------------------------------------------------------
# 2. ZeroFrame.exe - GPU Pre-Warming Engine + Native Dark-Mode Direct2D GUI
# ------------------------------------------------------------------------------
add_executable(ZeroFrame WIN32
    src/main.cpp
    src/common/win_helpers.h
    src/common/config_manager.h
    src/common/config_manager.cpp
    src/engine/desktop_hook.h
    src/engine/desktop_hook.cpp
    src/engine/media_engine.h
    src/engine/media_engine.cpp
    src/engine/frame_extractor.h
    src/engine/frame_extractor.cpp
    src/ui/gui_window.h
    src/ui/gui_window.cpp
    src/ui/tray_icon.h
    src/ui/tray_icon.cpp
)

target_include_directories(ZeroFrame PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(ZeroFrame PRIVATE ${ZEROFRAME_COMPILE_DEFS})

target_link_libraries(ZeroFrame PRIVATE
    d3d11.lib
    dxgi.lib
    d2d1.lib
    dwrite.lib
    windowscodecs.lib
    dwmapi.lib
    mfplat.lib
    mfuuid.lib
    mfreadwrite.lib
    wtsapi32.lib
    advapi32.lib
    userenv.lib
    shell32.lib
    ole32.lib
    oleaut32.lib
    shlwapi.lib
    user32.lib
    gdi32.lib
    uuid.lib
)

if(MSVC)
    foreach(tgt ZeroFrameSvc ZeroFrame)
        target_compile_options(${tgt} PRIVATE
            /W4
            /permissive-
            /Zc:__cplusplus
            /utf-8
            $<$<CONFIG:Release>:/O2 /Oi /GL /Gy>
        )
        target_link_options(${tgt} PRIVATE
            $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
        )
    endforeach()
endif()
