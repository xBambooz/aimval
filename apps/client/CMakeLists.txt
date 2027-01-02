add_executable(aimval WIN32 main.cpp frame_loop.cpp frame_report.cpp)
if(WIN32)
    aimval_windows_resources(aimval "AimVal" "aimval" "aimval.exe" "AimVal.Client")
endif()
if(MSVC)
    set_property(SOURCE frame_loop.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
endif()
target_sources(aimval PRIVATE map_session.cpp map_offscreen.cpp drill_session.cpp impact_emitters.cpp death_camera.cpp)
target_link_libraries(aimval PRIVATE av_core av_platform av_input av_latency av_render av_sim av_assets)
if(WIN32)
    target_link_libraries(aimval PRIVATE shell32)
endif()
target_sources(aimval PRIVATE drill_draw.cpp ${AV_SMOKE_DRAW} smoke_capture.cpp contrail_vfx.cpp bladestorm_vfx.cpp agent_world_fx.cpp flash_fx.cpp raze_vfx.cpp ${AV_AGENT_CUES})
target_sources(aimval PRIVATE kill_banner.cpp)
target_sources(aimval PRIVATE ingame_hud.cpp chat_session.cpp chat_hud.cpp match_chat_emoji.cpp replay_bar.cpp ability_screen_fx.cpp)
target_link_libraries(aimval PRIVATE av_assets)
target_include_directories(aimval SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
target_sources(aimval PRIVATE drill_audio.cpp hush_audio.cpp)
target_link_libraries(aimval PRIVATE av_audio)
target_sources(aimval PRIVATE online_session.cpp duel_announcer.cpp)
target_link_libraries(aimval PRIVATE av_net winhttp crypt32 windowscodecs d3dcompiler)
if(WIN32)
    target_link_libraries(aimval PRIVATE wintrust advapi32 ole32)
endif()

# Local builds find the same SDK the Dev publisher passes. Live passes an empty path.
set(ngx_sdk "$ENV{AIMVAL_NGX_SDK}")
if(NOT ngx_sdk AND EXISTS "$ENV{LOCALAPPDATA}/AimVal/NgxSdk/include/nvsdk_ngx.h")
    file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/AimVal/NgxSdk" ngx_sdk)
endif()
set(AIMVAL_NGX_SDK "${ngx_sdk}" CACHE PATH "NGX SDK for the experimental Frame Warp build")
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
    ../../game/screens/collection_preview.cpp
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
target_link_libraries(av_player_settings PRIVATE unofficial::sqlite3::sqlite3 av_platform av_installer_common_client av_sim bcrypt crypt32 winhttp ZLIB::ZLIB)
if(WIN32)
    target_link_libraries(av_player_settings PRIVATE ws2_32)
endif()
if(AIMVAL_TEST_PUBLIC_KEY)
    target_compile_definitions(av_player_settings PRIVATE AIMVAL_DISTRIBUTION_TEST)
    target_compile_definitions(aimval PRIVATE AIMVAL_DISTRIBUTION_TEST)
endif()
target_link_libraries(av_player_settings PRIVATE av_input av_sim)
target_link_libraries(aimval PRIVATE imgui::imgui av_player_settings)
if(WIN32)
    target_link_libraries(aimval PRIVATE comctl32 comdlg32 hid setupapi)
else()
    target_link_libraries(aimval PRIVATE av_imgui_backends PkgConfig::ICU)
endif()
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
add_custom_command(TARGET aimval_data POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/game/screens/documents"
        "$<TARGET_FILE_DIR:aimval>/data/ui/screens"
    VERBATIM
)
# Wooting Analog SDK distributable (MPL-2.0), shipped next to the client so the calibration lab
# reads analog keys without a system SDK install. Offline configures skip it and fall back to HID.
set(AIMVAL_WOOTING_SDK_VERSION 0.9.1)
set(AIMVAL_WOOTING_SDK_DIR "${PROJECT_BINARY_DIR}/_deps/wooting-analog-sdk-${AIMVAL_WOOTING_SDK_VERSION}")
if(WIN32)
    set(_wooting_file release/wooting_analog_sdk_dist.dll)
    set(_wooting_package x86_64-pc-windows-msvc.zip)
    set(_wooting_hash 27b3b868f4005018d3638e0f485942272134e1e09be1db1747ccc63f33fc187a)
elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(_wooting_file release/libwooting_analog_sdk_dist.so)
    set(_wooting_package x86_64-unknown-linux-gnu.tar.gz)
    set(_wooting_hash 8df8ae7ff41c46e57aa9f8a5fa52e1ed82cf88e5dc1b90693fbc87a6213d4a11)
endif()
if(_wooting_file)
    set(AIMVAL_WOOTING_SDK_DLL "${AIMVAL_WOOTING_SDK_DIR}/${_wooting_file}")
    if(NOT EXISTS "${AIMVAL_WOOTING_SDK_DLL}")
        set(_wooting_zip "${AIMVAL_WOOTING_SDK_DIR}.archive")
        file(DOWNLOAD
            "https://github.com/WootingKb/wooting-analog-sdk/releases/download/v${AIMVAL_WOOTING_SDK_VERSION}/wooting-analog-sdk-v${AIMVAL_WOOTING_SDK_VERSION}-${_wooting_package}"
            "${_wooting_zip}"
            EXPECTED_HASH SHA256=${_wooting_hash}
            STATUS _wooting_status)
        list(GET _wooting_status 0 _wooting_code)
        if(_wooting_code EQUAL 0)
            file(ARCHIVE_EXTRACT INPUT "${_wooting_zip}" DESTINATION "${AIMVAL_WOOTING_SDK_DIR}"
                PATTERNS ${_wooting_file})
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
endif()

add_dependencies(aimval aimval_data)
