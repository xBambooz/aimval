add_executable(AimValServer main.cpp)
aimval_windows_resources(AimValServer "AimVal Server" "AimValServer" "AimValServer.exe" "AimVal.Server")
target_compile_definitions(AimValServer PRIVATE UNICODE _UNICODE)
target_link_libraries(AimValServer PRIVATE av_distribution nlohmann_json::nlohmann_json ole32 shell32)
set_property(TARGET AimValServer PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
