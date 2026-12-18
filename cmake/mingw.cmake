# Settings for building the Windows binaries with Clang and MinGW-w64 (cross-compiling from macOS or Linux).
# Included after the targets exist so these flags come after their own.
if(NOT MINGW)
    return()
endif()

foreach(target gfx capsaicin)
    # Both turn every warning into an error; MSVC-only code paths warn under Clang.
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
    # gfx.h uses vsnprintf without including <cstdio>.
    target_compile_options(${target} PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-include cstdio>)
endforeach()

# D3D12MemoryAllocator and gfx (gfx_mingw_uuids.h) include dxguids.h under MinGW; it ships with Microsoft's DirectX-Headers
# (matching gfx's Agility SDK version).
include(FetchContent)
FetchContent_Declare(
    DirectX-Headers
    GIT_REPOSITORY https://github.com/microsoft/DirectX-Headers.git
    GIT_TAG        v1.618.2
    GIT_SHALLOW    TRUE
    SOURCE_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/third_party/DirectX-Headers"
    SOURCE_SUBDIR  headers-only # only the headers are needed, don't add its CMake project
)
FetchContent_MakeAvailable(DirectX-Headers)
foreach(target D3D12MemoryAllocator gfx)
    if(TARGET ${target})
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/DirectX-Headers/include/dxguids")
    endif()
endforeach()
target_compile_definitions(D3D12MemoryAllocator PRIVATE GFX_MINGW_UUIDS_D3D12_ONLY)
target_compile_options(D3D12MemoryAllocator PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/third_party/gfx/gfx_mingw_uuids.h")
# imgui's Win32 backend uses DWM.
target_link_libraries(gfx PUBLIC dwmapi)
