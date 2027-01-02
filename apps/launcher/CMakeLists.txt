if(NOT WIN32)
    add_executable(aimval-launcher linux.cpp)
    target_link_libraries(aimval-launcher PRIVATE av_installer_common_client av_platform av_core)
    return()
endif()

add_executable(AimValLauncher WIN32 main.cpp)
aimval_windows_resources(AimValLauncher "AimVal Launcher" "AimValLauncher" "AimValLauncher.exe" "AimVal.Launcher")
target_link_libraries(AimValLauncher PRIVATE av_distribution)
target_sources(AimValLauncher PRIVATE ../installer_common/fonts/roboto.rc)
target_include_directories(AimValLauncher PRIVATE ../installer_common/fonts)
set_property(TARGET AimValLauncher PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
