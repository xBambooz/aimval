# Standalone, no engine, Windows SDK or proprietary assets required.
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(AimValRenderMtContracts LANGUAGES CXX)
    enable_testing()
endif()
add_executable(aimval_render_mt_contract_tests ../render_mt_contract_tests.cpp)
target_compile_features(aimval_render_mt_contract_tests PRIVATE cxx_std_20)
target_include_directories(aimval_render_mt_contract_tests PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../../engine/render/include")
add_test(NAME aimval_render_mt_contracts COMMAND aimval_render_mt_contract_tests)
set_tests_properties(aimval_render_mt_contracts PROPERTIES LABELS "render-mt")
