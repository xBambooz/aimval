add_library(av_import_inputs STATIC ${AV_IMPORT_INPUTS})
target_include_directories(av_import_inputs PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# Map packs depend on their converter as well as their input files.
set(map_recipe_sources
    "${CMAKE_CURRENT_SOURCE_DIR}/manifest_keys.inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/map_ao.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/map_ao.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/sources.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/sources.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/map_texture_dedup.hpp"
    "${PROJECT_SOURCE_DIR}/engine/assets/include/av/assets/image.hpp"
    "${PROJECT_SOURCE_DIR}/engine/assets/include/av/assets/map_visual.hpp"
    "${PROJECT_SOURCE_DIR}/engine/assets/src/gltf.cpp"
    "${PROJECT_SOURCE_DIR}/engine/assets/src/image.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${map_recipe_sources})
set(map_recipe "")
foreach(source IN LISTS map_recipe_sources)
    file(SHA256 "${source}" source_hash)
    string(APPEND map_recipe "${source_hash}")
endforeach()
string(SHA256 map_recipe "${map_recipe}")
string(SUBSTRING "${map_recipe}" 0 16 map_recipe)
set_property(SOURCE sources.cpp APPEND PROPERTY COMPILE_DEFINITIONS "AV_MAP_RECIPE=0x${map_recipe}ULL")
# The map importer inflates the upstream object-level PVS bake (pvsobj.json.gz).
find_package(ZLIB REQUIRED)
target_link_libraries(av_import_inputs PUBLIC av_assets av_core av_platform av_render
    PRIVATE ZLIB::ZLIB basisu::basisu_encoder)
add_executable(aimval_import main.cpp agent_sources.cpp)
target_link_libraries(aimval_import PRIVATE av_import_inputs av_audio)
