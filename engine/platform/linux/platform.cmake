# The renderer stays on D3D11. DXVK Native turns it into Vulkan, and SDL3 owns the window.
find_package(PkgConfig REQUIRED)
# DXVK loads the shared SDL3 to read the window, so the client has to use the same copy.
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3>=3.2)
pkg_check_modules(DXVK REQUIRED IMPORTED_TARGET dxvk-d3d11>=3.0 dxvk-dxgi>=3.0)
pkg_check_modules(VKD3D_SHADER REQUIRED IMPORTED_TARGET libvkd3d-shader>=1.12)

include_directories("${PROJECT_SOURCE_DIR}/engine/platform/linux/include"
    "${PROJECT_SOURCE_DIR}/engine/input/include")
include_directories(SYSTEM ${DXVK_INCLUDE_DIRS})

# Same names as the Windows import libraries, so the modules link them the same way.
add_library(winhttp STATIC engine/platform/linux/src/winhttp.cpp)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.85)
target_link_libraries(winhttp PRIVATE PkgConfig::CURL av_platform)

pkg_check_modules(SECRET REQUIRED IMPORTED_TARGET libsecret-1)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(crypt32 STATIC engine/platform/linux/src/crypto.cpp)
target_link_libraries(crypt32 PRIVATE PkgConfig::SECRET OpenSSL::Crypto)
add_library(bcrypt INTERFACE)
target_link_libraries(bcrypt INTERFACE crypt32)
pkg_check_modules(ICU REQUIRED IMPORTED_TARGET icu-i18n icu-uc)

add_library(d3d11 INTERFACE)
target_link_libraries(d3d11 INTERFACE PkgConfig::DXVK)
add_library(dxgi INTERFACE)
target_link_libraries(dxgi INTERFACE PkgConfig::DXVK)
add_library(d3dcompiler STATIC engine/platform/linux/src/d3dcompiler.cpp)
target_link_libraries(d3dcompiler PUBLIC PkgConfig::VKD3D_SHADER)

add_library(av_platform STATIC
    engine/platform/linux/src/dialogs.cpp
    engine/platform/linux/src/keys.cpp
    engine/platform/linux/src/reflex.cpp
    engine/platform/linux/src/system_font.cpp
    engine/platform/linux/src/win32.cpp
    engine/platform/linux/src/window.cpp
)
target_include_directories(av_platform PUBLIC engine/platform/include)
pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
target_link_libraries(av_platform PUBLIC PkgConfig::SDL3 PRIVATE av_core PkgConfig::FONTCONFIG)

add_library(av_input STATIC engine/input/src/module.cpp engine/platform/linux/src/input.cpp)
target_include_directories(av_input PUBLIC engine/input/include)
target_link_libraries(av_input PUBLIC av_platform PRIVATE av_core)

# PNG files and avatars, which use WIC on Windows. Needs av_assets, which comes later.
add_library(windowscodecs STATIC engine/platform/linux/src/image_file.cpp)
find_package(Stb REQUIRED)
target_include_directories(windowscodecs SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
target_link_libraries(windowscodecs PRIVATE av_assets)

pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswscale libavutil)

# The DX11 backend is Windows only in vcpkg.
include(FetchContent)
FetchContent_Declare(imgui_backends
    URL "https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.91.9"
    URL_HASH SHA256=3872a5f90df78fced023c1945f4466b654fd74573370b77b17742149763a7a7c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR aimval-unused
)
FetchContent_MakeAvailable(imgui_backends)
find_package(imgui CONFIG REQUIRED)
add_library(av_imgui_backends STATIC
    "${imgui_backends_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
    engine/platform/linux/src/imgui_win32.cpp
)
target_include_directories(av_imgui_backends SYSTEM PUBLIC "${imgui_backends_SOURCE_DIR}/backends")
target_link_libraries(av_imgui_backends PUBLIC imgui::imgui PkgConfig::SDL3 d3d11 d3dcompiler)

# libstdc++ runs std::execution::par on TBB.
pkg_check_modules(TBB REQUIRED IMPORTED_TARGET tbb)

# vcpkg's static OpenSSL, zlib and FreeType must not replace the ones curl, FFmpeg and
# fontconfig were built with.
add_link_options("LINKER:--exclude-libs,ALL")
