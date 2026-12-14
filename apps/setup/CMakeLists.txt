add_executable(AimValSetup WIN32 main.cpp)
aimval_windows_resources(AimValSetup "AimVal Setup" "AimValSetup" "AimValSetup.exe" "AimVal.Setup")
target_link_libraries(AimValSetup PRIVATE av_distribution)
set_property(TARGET AimValSetup PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
