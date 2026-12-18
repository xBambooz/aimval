add_executable(aimval WIN32 main.cpp frame_loop.cpp frame_report.cpp)
aimval_windows_resources(aimval "AimVal" "aimval" "aimval.exe" "AimVal.Client")
target_sources(aimval PRIVATE map_session.cpp map_offscreen.cpp drill_session.cpp impact_emitters.cpp death_camera.cpp)
target_link_libraries(aimval PRIVATE av_core av_platform av_input av_latency av_render av_sim av_assets shell32)
target_sources(aimval PRIVATE drill_draw.cpp ${AV_SMOKE_DRAW} smoke_capture.cpp contrail_vfx.cpp bladestorm_vfx.cpp agent_world_fx.cpp flash_fx.cpp raze_vfx.cpp)
target_sources(aimval PRIVATE kill_banner.cpp)
target_sources(aimval PRIVATE ingame_hud.cpp ability_screen_fx.cpp)
target_link_libraries(aimval PRIVATE av_assets)
target_sources(aimval PRIVATE drill_audio.cpp)
target_link_libraries(aimval PRIVATE av_audio)
target_sources(aimval PRIVATE online_session.cpp quick_host_process.cpp quick_host_session.cpp duel_announcer.cpp)
target_link_libraries(aimval PRIVATE av_net winhttp wintrust crypt32 advapi32)
target_compile_definitions(aimval PRIVATE AV_QUICK_HOST_VERSION="${AV_QUICK_HOST_VERSION}")
target_link_libraries(aimval PRIVATE windowscodecs ole32 d3dcompiler)

set(AIMVAL_NGX_SDK "$ENV{AIMVAL_NGX_SDK}" CACHE PATH "NGX SDK for the experimental Frame Warp build")
if(AIMVAL_NGX_SDK)
    target_sources(aimval PRIVATE frame_warp.cpp)
    target_compile_definitions(aimval PRIVATE AIMVAL_FRAME_WARP)
    target_include_directories(aimval PRIVATE "${AIMVAL_NGX_SDK}/include")
    target_link_libraries(aimval PRIVATE
        debug "${AIMVAL_NGX_SDK}/lib/Windows_x86_64/nvsdk_ngx_d_dbg.lib"
        optimized "${AIMVAL_NGX_SDK}/lib/Windows_x86_64/nvsdk_ngx_d.lib"
        advapi32 version)
endif()

find_package(imgui CONFIG REQUIRED)
target_sources(aimval PRIVATE overlay.cpp)
target_compile_definitions(aimval PRIVATE "$<$<CONFIG:Debug>:AV_DEV_OVERLAY>")
target_sources(aimval PRIVATE menus.cpp menu_settings.cpp)
target_sources(aimval PRIVATE
    ../../game/screens/player_screens.cpp
    ../../game/screens/screen_lobby.cpp
    ../../game/screens/screen_playlist.cpp
    ../../game/screens/lobby_art.cpp
    ../../game/screens/screen_settings.cpp
    ../../game/screens/screen_import.cpp
    ../../game/screens/screen_collection.cpp
    ../../game/screens/screen_calibration.cpp
    ../../engine/calibration/wooting/wooting_adapter.cpp
    ../../game/screens/screen_creator.cpp
    ../../game/screens/screen_duel_setups.cpp
    ../../game/screens/creator_map.cpp
    ../../game/screens/creator_detailed.cpp
    ../../game/screens/i18n.cpp
    ../../game/screens/ui_preferences.cpp
    ../../game/screens/sens_tools.cpp
    ../../game/screens/valorant_preview.cpp
    ../../game/screens/collection_catalog.cpp
)
target_include_directories(aimval PRIVATE ../../game/screens .)
target_link_libraries(aimval PRIVATE av_ui)
find_package(ZLIB REQUIRED)
add_library(av_player_settings STATIC
    ../../game/services/workshop.cpp
    ../../game/services/workshop_replay.cpp
    ../../game/services/player_settings.cpp ../../game/services/valorant_import.cpp
    ../../game/services/player_data.cpp
    ../../game/services/migration.cpp
    ../../game/services/updates.cpp
    ../../game/services/discord_presence.cpp)
target_include_directories(av_player_settings PUBLIC ../../game/services)
target_link_libraries(av_player_settings PUBLIC av_core)
target_link_libraries(av_player_settings PRIVATE unofficial::sqlite3::sqlite3 bcrypt av_platform av_installer_common_client av_sim winhttp ws2_32 ZLIB::ZLIB crypt32)
if(AIMVAL_TEST_PUBLIC_KEY)
    target_compile_definitions(av_player_settings PRIVATE AIMVAL_DISTRIBUTION_TEST)
    target_compile_definitions(aimval PRIVATE AIMVAL_DISTRIBUTION_TEST)
endif()
target_link_libraries(av_player_settings PRIVATE av_sim)
target_link_libraries(aimval PRIVATE imgui::imgui av_player_settings comctl32 comdlg32 hid setupapi)
if(AIMVAL_TRACY)
    target_link_libraries(aimval PRIVATE Tracy::TracyClient)
    target_compile_definitions(aimval PRIVATE AIMVAL_TRACY)
endif()
if(AIMVAL_ALLOC_PROBE)
    target_sources(aimval PRIVATE alloc_probe.cpp)
    target_compile_definitions(aimval PRIVATE AIMVAL_ALLOC_PROBE)
endif()

add_custom_target(aimval_data
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/data"
        "$<TARGET_FILE_DIR:aimval>/data"
    VERBATIM
)
if(AIMVAL_PRIVATE)
    add_custom_command(TARGET aimval_data POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/private/data"
            "$<TARGET_FILE_DIR:aimval>/data"
        VERBATIM)
endif()
add_custom_command(TARGET aimval_data POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/game/screens/documents"
        "$<TARGET_FILE_DIR:aimval>/data/ui/screens"
    VERBATIM
)
add_custom_target(aimval_copy_quick_host
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "$<TARGET_FILE_DIR:aimval_quick_host>"
        "$<TARGET_FILE_DIR:aimval>"
    DEPENDS aimval_quick_host
    VERBATIM
)
# Wooting Analog SDK distributable (MPL-2.0), shipped next to aimval.exe so the calibration lab
# reads analog keys without a system SDK install. Offline configures skip it and fall back to HID.
set(AIMVAL_WOOTING_SDK_VERSION 0.9.1)
set(AIMVAL_WOOTING_SDK_DIR "${PROJECT_BINARY_DIR}/_deps/wooting-analog-sdk-${AIMVAL_WOOTING_SDK_VERSION}")
set(AIMVAL_WOOTING_SDK_DLL "${AIMVAL_WOOTING_SDK_DIR}/release/wooting_analog_sdk_dist.dll")
if(NOT EXISTS "${AIMVAL_WOOTING_SDK_DLL}")
    set(_wooting_zip "${AIMVAL_WOOTING_SDK_DIR}.zip")
    file(DOWNLOAD
        "https://github.com/WootingKb/wooting-analog-sdk/releases/download/v${AIMVAL_WOOTING_SDK_VERSION}/wooting-analog-sdk-v${AIMVAL_WOOTING_SDK_VERSION}-x86_64-pc-windows-msvc.zip"
        "${_wooting_zip}"
        EXPECTED_HASH SHA256=27b3b868f4005018d3638e0f485942272134e1e09be1db1747ccc63f33fc187a
        STATUS _wooting_status)
    list(GET _wooting_status 0 _wooting_code)
    if(_wooting_code EQUAL 0)
        file(ARCHIVE_EXTRACT INPUT "${_wooting_zip}" DESTINATION "${AIMVAL_WOOTING_SDK_DIR}"
            PATTERNS release/wooting_analog_sdk_dist.dll)
    else()
        message(WARNING "Wooting Analog SDK download failed (${_wooting_status}); calibration uses HID only")
    endif()
    file(REMOVE "${_wooting_zip}")
endif()
if(EXISTS "${AIMVAL_WOOTING_SDK_DLL}")
    add_custom_command(TARGET aimval POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AIMVAL_WOOTING_SDK_DLL}" "$<TARGET_FILE_DIR:aimval>"
        VERBATIM)
endif()

target_include_directories(aimval PRIVATE "${PROJECT_BINARY_DIR}/apps/quick_host")
add_dependencies(aimval quick_host_digest aimval_data aimval_copy_quick_host)
