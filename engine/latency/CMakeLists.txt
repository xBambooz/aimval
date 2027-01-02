if(WIN32)
    include(FetchContent)
    set(nvapi_commit 51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e)
    FetchContent_Declare(nvapi
        URL "https://codeload.github.com/NVIDIA/nvapi/tar.gz/${nvapi_commit}"
        URL_HASH SHA256=8231f0c4ddd2473e34d891bc4a627f02cb7d01a43c5e69ed8670c85e00a89cdc
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nvapi)

    target_include_directories(av_latency PRIVATE "${nvapi_SOURCE_DIR}")
    target_link_libraries(av_latency PRIVATE "${nvapi_SOURCE_DIR}/amd64/nvapi64.lib")
endif()

# AMD's MIT-licensed DX11 SDK is vendored at v2.0.0a; its header loads the
# installed Radeon driver interface dynamically (no additional DLL to ship).
option(AIMVAL_AMD_ANTILAG2 "Build AMD Radeon Anti-Lag 2 on x64 Windows" ON)
if(AIMVAL_AMD_ANTILAG2 AND WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
   (CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$" OR
    MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64" OR CMAKE_GENERATOR_PLATFORM STREQUAL "x64"))
    target_include_directories(av_latency PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/amd")
    target_compile_definitions(av_latency PRIVATE AV_AMD_ANTILAG2=1)
else()
    target_compile_definitions(av_latency PRIVATE AV_AMD_ANTILAG2=0)
endif()
