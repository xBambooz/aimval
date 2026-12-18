add_executable(aimval_import main.cpp agent_sources.cpp ${AV_IMPORT_INPUTS})
target_include_directories(aimval_import PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(aimval_import PRIVATE av_assets av_core av_platform av_render)
target_link_libraries(aimval_import PRIVATE av_audio)
# The map importer inflates the upstream object-level PVS bake (pvsobj.json.gz).
find_package(ZLIB REQUIRED)
target_link_libraries(aimval_import PRIVATE ZLIB::ZLIB basisu::basisu_encoder)
