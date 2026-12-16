cmake_minimum_required(VERSION 3.20)
project(aimval_render_mt_pacing_tests LANGUAGES CXX)
enable_testing()
add_executable(render_mt_pacing_tests pacing_tests.cpp)
target_compile_features(render_mt_pacing_tests PRIVATE cxx_std_20)
target_include_directories(render_mt_pacing_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../engine/latency/include")
add_test(NAME render_mt_pacing_tests COMMAND render_mt_pacing_tests)
