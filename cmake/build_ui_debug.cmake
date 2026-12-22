# Runs before the app links. In Debug builds it builds serva_ui.dll first,
# so the app can load the UI library when it starts (and reload it later).
if(NOT SERVA_CONFIG STREQUAL "Debug")
    return()
endif()
execute_process(
    COMMAND "${SERVA_CMAKE}" --build "${SERVA_BUILD_DIR}" --config Debug --target serva_ui
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "Building serva_ui.dll failed")
endif()
