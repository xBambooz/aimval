add_executable(aimval_import main.cpp sources.cpp map_ao.cpp)
target_sources(aimval_import PRIVATE agent_sources.cpp skin_plan.cpp)
target_link_libraries(aimval_import PRIVATE av_assets av_core av_platform av_render)
target_link_libraries(aimval_import PRIVATE av_audio)
# The map importer inflates the upstream object-level PVS bake (pvsobj.json.gz).
find_package(ZLIB REQUIRED)
target_link_libraries(aimval_import PRIVATE ZLIB::ZLIB basisu::basisu_encoder)
