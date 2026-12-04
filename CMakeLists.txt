cmake_minimum_required(VERSION 3.24)
project(NativePdfViewer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(pdf_viewer_core STATIC
    src/annotations.h
    src/annotations.cpp
    src/ocr_service.h
    src/ocr_service.cpp
    src/pdf_document.h
    src/pdf_document.cpp
    src/recent_files.h
    src/recent_files.cpp
    src/renderer.h
    src/renderer.cpp
    src/viewer_state.h
    src/viewer_state.cpp
)

target_include_directories(pdf_viewer_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(pdf_viewer_core
    PUBLIC
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
)

target_compile_options(pdf_viewer_core
    PUBLIC
        /W4
        /permissive-
        /EHsc
        /Zc:__cplusplus
        /utf-8
        /bigobj
)

target_link_libraries(pdf_viewer_core
    PUBLIC
        d3d11
        dxgi
        d2d1
        dwrite
        windowscodecs
        windowsapp
        windows.data.pdf
)

add_executable(pdf_viewer WIN32
    src/main.cpp
    src/app_window.h
    src/app_window.cpp
    app.manifest
)

target_link_libraries(pdf_viewer
    PRIVATE
        pdf_viewer_core
        comctl32
        dwmapi
        shell32
        ole32
        user32
        gdi32
        advapi32
)

target_link_options(pdf_viewer
    PRIVATE
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
)

add_executable(pdf_render_test
    tests/pdf_render_test.cpp
)

target_link_libraries(pdf_render_test
    PRIVATE
        pdf_viewer_core
)

add_test(NAME pdf_render_test COMMAND pdf_render_test)
