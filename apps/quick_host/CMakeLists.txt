file(READ "${PROJECT_SOURCE_DIR}/vcpkg.json" manifest)
string(JSON quick_host_version GET "${manifest}" version-string)

find_package(LibDataChannel CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_executable(aimval_quick_host main.cpp)
target_link_libraries(aimval_quick_host PRIVATE
    av_core
    av_sim
    av_net
    LibDataChannel::LibDataChannel
    Threads::Threads
)
target_compile_definitions(aimval_quick_host PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    AV_QUICK_HOST_VERSION="${quick_host_version}"
)
