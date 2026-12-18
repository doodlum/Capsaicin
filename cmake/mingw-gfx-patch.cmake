# Applies cmake/patches/gfx-mingw.patch to the gfx submodule when building with MinGW-w64 (the macOS
# cross-build): the D3D12 headers' MinGW calling convention for struct-returning methods, IID declarations
# for MinGW's __uuidof, PIX (MSVC-only) left out, and a UTF-8 path conversion that needs no named locale.
# The patch is applied once; a submodule that already has it is left alone.
if(NOT MINGW)
    return()
endif()
find_package(Git REQUIRED)
set(_gfx_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/gfx")
set(_gfx_patch "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/gfx-mingw.patch")
execute_process(COMMAND ${GIT_EXECUTABLE} apply --reverse --check "${_gfx_patch}"
    WORKING_DIRECTORY "${_gfx_dir}" RESULT_VARIABLE _gfx_patched OUTPUT_QUIET ERROR_QUIET)
if(NOT _gfx_patched EQUAL 0)
    execute_process(COMMAND ${GIT_EXECUTABLE} apply "${_gfx_patch}"
        WORKING_DIRECTORY "${_gfx_dir}" RESULT_VARIABLE _gfx_apply_result)
    if(NOT _gfx_apply_result EQUAL 0)
        message(FATAL_ERROR "Could not apply ${_gfx_patch} to third_party/gfx")
    endif()
    message(STATUS "Applied gfx-mingw.patch to third_party/gfx")
endif()
