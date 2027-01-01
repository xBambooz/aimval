add_executable(AimValSetup WIN32 main.cpp)
aimval_windows_resources(AimValSetup "AimVal Setup" "AimValSetup" "AimValSetup.exe" "AimVal.Setup")
target_link_libraries(AimValSetup PRIVATE av_distribution)
target_sources(AimValSetup PRIVATE ../installer_common/fonts/roboto.rc)
target_include_directories(AimValSetup PRIVATE ../installer_common/fonts)
set_property(TARGET AimValSetup PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
