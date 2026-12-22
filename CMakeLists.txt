cmake_minimum_required(VERSION 3.14)
project(serva VERSION 0.1.0 LANGUAGES C RC)

include(FetchContent)
FetchContent_Declare(cui
    GIT_REPOSITORY https://github.com/yappologistic/CUI.git
    GIT_TAG v1.5.0)
FetchContent_MakeAvailable(cui)

# UI code as a DLL. Debug builds load it at start and reload it while running.
add_library(serva_ui SHARED ui.c)
target_link_libraries(serva_ui PRIVATE cui::cui)
target_compile_definitions(serva_ui PRIVATE SERVA_UI_EXPORTS)
set_target_properties(serva_ui PROPERTIES EXCLUDE_FROM_ALL TRUE)

# Same UI, built by the hot reload inside the running Debug app.
# The hot build passes a relative OutDir (Debug/hot/<n>/), so the DLL and
# its PDB land in a new folder each time. That avoids the debugger's file locks.
add_library(serva_ui_hot SHARED ui.c)
target_link_libraries(serva_ui_hot PRIVATE cui::cui)
target_compile_definitions(serva_ui_hot PRIVATE SERVA_UI_EXPORTS)
set_target_properties(serva_ui_hot PROPERTIES
    EXCLUDE_FROM_ALL TRUE
    OUTPUT_NAME serva_ui
    PDB_OUTPUT_DIRECTORY "$(OutDir)"
    PDB_OUTPUT_DIRECTORY_DEBUG "$(OutDir)")

add_executable(serva main.c app.rc)
# Release: ui.c is compiled into the exe, so there is one file and no hot reload.
target_sources(serva PRIVATE $<$<NOT:$<CONFIG:Debug>>:ui.c>)
target_compile_definitions(serva PRIVATE
    $<$<CONFIG:Debug>:SERVA_HOT_RELOAD>
    $<$<CONFIG:Debug>:SERVA_CMAKE_COMMAND="${CMAKE_COMMAND}">
    $<$<CONFIG:Debug>:SERVA_BUILD_DIR="${CMAKE_BINARY_DIR}">
    $<$<CONFIG:Debug>:SERVA_SOURCE_DIR="${CMAKE_SOURCE_DIR}">)
# Debug builds serva_ui.dll first; Release builds skip this step.
add_custom_command(TARGET serva PRE_BUILD
    COMMAND ${CMAKE_COMMAND}
        "-DSERVA_CONFIG=$<CONFIG>"
        "-DSERVA_CMAKE=${CMAKE_COMMAND}"
        "-DSERVA_BUILD_DIR=${CMAKE_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_ui_debug.cmake"
    VERBATIM)
target_link_libraries(serva PRIVATE cui::cui iphlpapi pdh ws2_32 winhttp ole32 oleaut32 wbemuuid dxgi dxguid)
cui_app_target(serva)
