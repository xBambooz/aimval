find_package(doctest CONFIG REQUIRED)

# Only this library knows the checkout path. It keeps the strict cache key.
add_library(aimval_test_paths STATIC test_paths.cpp)
target_compile_definitions(aimval_test_paths PRIVATE
    AV_PATH_ROOT="${PROJECT_SOURCE_DIR}" AV_PATH_CONFIG="${CMAKE_BUILD_TYPE}")

# Test objects may come from another checkout, so they must never contain a path to read files from.
function(aimval_shared_test_objects target)
    target_link_libraries(${target} PRIVATE aimval_test_paths)
    set(header "${PROJECT_SOURCE_DIR}/apps/tests/test_paths.hpp")
    if(MSVC)
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${header}>")
    else()
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${header}>")
    endif()
    if(MSVC AND AIMVAL_SCCACHE)
        # sccache reads /d1trimfile as an input file, so this one needs the dash.
        file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}" root)
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-d1trimfile:${root}>")
        set(launcher "${CMAKE_CXX_COMPILER_LAUNCHER}")
        list(TRANSFORM launcher REPLACE "^SCCACHE_BASEDIRS=.*" "SCCACHE_BASEDIRS=${PROJECT_SOURCE_DIR}")
        set_target_properties(${target} PROPERTIES CXX_COMPILER_LAUNCHER "${launcher}")
    endif()
    cmake_language(EVAL CODE "cmake_language(DEFER CALL aimval_check_shared_test_objects ${target})")
endfunction()
function(aimval_check_shared_test_objects target)
    get_target_property(definitions ${target} COMPILE_DEFINITIONS)
    get_target_property(sources ${target} SOURCES)
    foreach(source IN LISTS sources)
        get_source_file_property(extra "${source}" COMPILE_DEFINITIONS)
        list(APPEND definitions ${extra})
    endforeach()
    string(FIND "${definitions}" "${PROJECT_SOURCE_DIR}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "${target} has a checkout path in a definition. Put it in test_paths.cpp instead.")
    endif()
endfunction()

find_package(ZLIB REQUIRED)

add_executable(aimval_tests
    core_tests.cpp
    import_path_containment_tests.cpp
    minimap_tests.cpp
    rope_visual_tests.cpp
    weapon_wheel_tests.cpp
    sim_collision.cpp
    sim_doors_tests.cpp
    sim_step_surface_tests.cpp
    sim_movement.cpp
    sim_trace.cpp
    sim_weapons.cpp
    sim_projectile_audit.cpp
    sim_head_hitbox_tests.cpp
    sim_player_shapes_tests.cpp
    sim_weapon_trace.cpp
    sim_weapon_benchmark.cpp
    sim_scene_doc_tests.cpp
    sim_lobby_tests.cpp
    practice_lineups_tests.cpp
    sim_playlist_tests.cpp
    sim_studio_tests.cpp
    sim_drill_tests.cpp
    sim_drill_move_dodge_tests.cpp
    sim_drill_trace.cpp
    sim_route_planner_tests.cpp
    sim_abilities.cpp
    sim_ability_trace.cpp
    net_moves.cpp
    net_movement_snapshot.cpp
    net_transport.cpp
)
# Allow the trace entry point to dispatch normal doctest invocations.
set_property(SOURCE core_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_doctest_main)
set_property(SOURCE sim_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_movement_main)
set_property(SOURCE sim_weapon_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_weapon_main)
if(WIN32)
    # The shipped programs use the same manifest.
    aimval_windows_resources(aimval_tests "AimVal Tests" "aimval_tests" "aimval_tests.exe" "AimVal.Tests")
endif()
target_link_libraries(aimval_tests PRIVATE doctest::doctest av_sim av_core av_net unofficial::sqlite3::sqlite3)
if(MSVC)
    target_link_options(aimval_tests PRIVATE /STACK:8388608)
endif()
target_include_directories(aimval_tests PRIVATE ../../engine/sim/src ../client ../../apps/installer_common
    ../../engine/input/include)
target_sources(aimval_tests PRIVATE launcher_notes_tests.cpp)
if(NOT AIMVAL_HEADLESS)
    target_sources(aimval_tests PRIVATE workshop_tests.cpp)
    set_property(SOURCE sim_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS AV_TEST_RENDERER)
    target_sources(aimval_tests PRIVATE discord_presence_tests.cpp)
    target_sources(aimval_tests PRIVATE ui_rml_tests.cpp)
    target_link_libraries(aimval_tests PRIVATE av_ui)
    target_sources(aimval_tests PRIVATE
        ui_rml_screens2_tests.cpp
        ui_rml_control_alignment_tests.cpp
        loading_motion_tests.cpp
        ../../game/screens/i18n.cpp
        ../../game/screens/ui_preferences.cpp
        ../../game/screens/sens_tools.cpp
        ../../game/screens/valorant_preview.cpp
        ../../game/screens/collection_catalog.cpp
    )
    target_include_directories(aimval_tests PRIVATE ../../game/screens ../client)
    target_sources(aimval_tests PRIVATE ui_settings_tests.cpp)
    target_sources(aimval_tests PRIVATE startup_files_tests.cpp)
    target_sources(aimval_tests PRIVATE update_notify_tests.cpp)
    target_sources(aimval_tests PRIVATE online_launch_tests.cpp)
    target_link_libraries(aimval_tests PRIVATE av_player_settings av_import_inputs)
    target_sources(aimval_tests PRIVATE
        assets_image_tests.cpp
        assets_pack_tests.cpp
        import_pvs_decode_tests.cpp
        assets_scene_tests.cpp
        ../import/agent_sources.cpp
        $<IF:$<BOOL:${WIN32}>,input_tests.cpp,input_linux_tests.cpp>
        latency_tests.cpp
        render_free_camera_tests.cpp
        alloc_probe_tests.cpp
        map_occlusion_tests.cpp
        render_pvs_tests.cpp
        render_agent_tests.cpp
        render_agent_combat_tests.cpp
        ability_montage_tests.cpp
        render_viewmodel_tests.cpp
        sim_ads_spray.cpp
        render_viewmodel_crosshair_tests.cpp
        ../client/map_session.cpp
    )
    target_sources(aimval_tests PRIVATE render_fallback_tests.cpp)
    target_include_directories(aimval_tests PRIVATE ../import ../client)
    target_include_directories(aimval_tests SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
    find_package(imgui CONFIG REQUIRED)
    target_link_libraries(aimval_tests PRIVATE ZLIB::ZLIB av_assets av_input av_latency av_render
        imgui::imgui meshoptimizer::meshoptimizer zstd::libzstd d3d11)
    target_sources(aimval_tests PRIVATE replay_tests.cpp playfix_tests.cpp ../client/drill_session.cpp
        ../client/impact_emitters.cpp impact_emitters_tests.cpp
        ../client/drill_audio.cpp ../client/hush_audio.cpp ../client/drill_draw.cpp ${AV_SMOKE_DRAW} ../client/contrail_vfx.cpp ../client/bladestorm_vfx.cpp ../client/flash_fx.cpp
        ../client/raze_vfx.cpp raze_vfx_tests.cpp ${AV_AGENT_CUES}
        ../../game/screens/creator_map.cpp
        creator_map_tests.cpp ../../game/screens/creator_detailed.cpp player_data_tests.cpp)
    target_sources(aimval_tests PRIVATE player_rank_tests.cpp mode_presentation_tests.cpp
        ../client/online_session.cpp
        ../client/ingame_hud.cpp ../client/chat_hud.cpp ../client/match_chat_emoji.cpp ../client/ability_screen_fx.cpp death_camera_tests.cpp ../client/death_camera.cpp killfeed_tests.cpp lobby_chat_tests.cpp
        ../client/duel_announcer.cpp ../client/kill_banner.cpp kill_banner_tests.cpp)
    add_executable(aimval_chat_emoji_test ../client/tests/chat_emoji_portable.cpp)
    target_include_directories(aimval_chat_emoji_test PRIVATE ../..)
    if(MSVC)
        target_compile_options(aimval_chat_emoji_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(aimval_chat_emoji_test PRIVATE -UNDEBUG)
    endif()
    add_dependencies(aimval_tests aimval_chat_emoji_test)
    add_test(NAME aimval_chat_emoji_test COMMAND aimval_chat_emoji_test)
    add_test(NAME aimval_ingame_chat COMMAND aimval_tests "--test-case=*chat*")
    target_link_libraries(aimval_tests PRIVATE av_audio windowscodecs winhttp crypt32 d3dcompiler)
    if(WIN32)
        target_link_libraries(aimval_tests PRIVATE ole32 wintrust advapi32)
    else()
        target_link_libraries(aimval_tests PRIVATE av_imgui_backends PkgConfig::ICU)
    endif()
    if(AIMVAL_ALLOC_PROBE)
        target_sources(aimval_tests PRIVATE ../client/alloc_probe.cpp)
        target_compile_definitions(aimval_tests PRIVATE AIMVAL_ALLOC_PROBE)
    endif()
endif()
aimval_shared_test_objects(aimval_tests)
if(AIMVAL_HEADLESS)
    add_test(NAME aimval_tests COMMAND aimval_tests --duration)
    set_tests_properties(aimval_tests PROPERTIES RESOURCE_LOCK playlist_fixture)
else()
    # Keep each file's fixtures together. New files automatically run in the remainder.
    set(pvs_files "*render_pvs_tests.cpp")
    set(model_files "*render_agent_tests.cpp,*render_viewmodel_tests.cpp")
    set(session_files "*playfix_tests.cpp")
    foreach(group pvs model session)
        add_test(NAME aimval_tests_${group} COMMAND aimval_tests --duration "--source-file=${${group}_files}")
    endforeach()
    add_test(NAME aimval_tests_rest COMMAND aimval_tests --duration
        "--source-file-exclude=${pvs_files},${model_files},${session_files}")
    set_tests_properties(aimval_tests_rest PROPERTIES RESOURCE_LOCK playlist_fixture)
    set_tests_properties(aimval_tests_pvs aimval_tests_model aimval_tests_session aimval_tests_rest
        PROPERTIES FIXTURES_SETUP client_parts FAIL_REGULAR_EXPRESSION "test cases: +0 +[|]")
    # Like the audio suite, keep exact CTest selection working without running any case twice.
    add_test(NAME aimval_tests COMMAND aimval_tests --count)
    set_tests_properties(aimval_tests PROPERTIES FIXTURES_REQUIRED client_parts)
endif()
add_test(NAME aimval_net_movement_snapshot_property
    COMMAND aimval_tests "--test-case=Movement snapshot property round trips")
set_tests_properties(aimval_net_movement_snapshot_property PROPERTIES LABELS slow)
add_test(NAME aimval_playlist_fixture COMMAND aimval_tests "--test-case=Playlist capture fixture")
set_tests_properties(aimval_playlist_fixture PROPERTIES RESOURCE_LOCK playlist_fixture)
if(NOT AIMVAL_HEADLESS)
    if(WIN32)
        add_test(NAME aimval_valorant_file_share
            COMMAND aimval_tests --test-case=VALORANT*settings*file*sharing*)
        add_test(NAME aimval_raw_input_focus_release
            COMMAND aimval_tests --test-case=Raw*input*releases*mouse*clipping*)
    endif()
    add_test(NAME aimval_online_launch COMMAND aimval_tests --test-case=online_launch)
    add_test(NAME aimval_death_camera COMMAND aimval_tests --test-case=*Death*camera*)
endif()
add_test(NAME aimval_practice_lineups COMMAND aimval_tests --test-case=practice_lineups)
add_test(NAME aimval_map_collision COMMAND aimval_tests --check-map-collision)
set_tests_properties(aimval_map_collision PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK map_terrain
    LABELS slow)
foreach(trace walk strafe jump crouch shift wall step)
    add_test(NAME aimval_trace_${trace}
        COMMAND aimval_tests --trace "${PROJECT_SOURCE_DIR}/traces/ascent-${trace}.jsonl")
    set_tests_properties(aimval_trace_${trace} PROPERTIES
        SKIP_RETURN_CODE 77 RESOURCE_LOCK map_terrain LABELS slow)
endforeach()
foreach(weapon vandal phantom sheriff operator)
    add_test(NAME aimval_shot_${weapon}
        COMMAND aimval_tests --trace "${PROJECT_SOURCE_DIR}/traces/shot-${weapon}.jsonl")
endforeach()

add_test(NAME aimval_drill_traces COMMAND aimval_tests --trace)
set_tests_properties(aimval_drill_traces PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK map_terrain
    LABELS slow)

# M8 ability traces replay the full drill sim and fail on any state or event drift.
add_test(NAME aimval_ability_traces COMMAND aimval_tests --ability-trace)

add_executable(aimval_drills sim_scene_doc_cli.cpp sim_drill_cli.cpp)
set_property(SOURCE sim_scene_doc_cli.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS main=aimval_scene_doc_main)
target_link_libraries(aimval_drills PRIVATE av_sim av_core)
aimval_shared_test_objects(aimval_drills)

find_program(CARGO_EXECUTABLE cargo REQUIRED)
add_test(NAME aimval_rust_net_codec_tests
    COMMAND "${CARGO_EXECUTABLE}" test --locked --manifest-path "${PROJECT_SOURCE_DIR}/rust/av_net_codec/Cargo.toml")
# Cargo also builds dependencies on a cold checkout.
set_tests_properties(aimval_rust_net_codec_tests PROPERTIES TIMEOUT 300)

# Both platforms replay the same checked-in traces. A validation build must
# fail when the map or drill data needed to exercise those traces is missing.
option(AIMVAL_REQUIRE_REPLAYS "Treat missing replay fixtures as failures" OFF)
get_property(registered_tests DIRECTORY PROPERTY TESTS)
list(FILTER registered_tests INCLUDE REGEX "^aimval_(trace_.*|shot_.*|drill_traces|ability_traces)$")
set_property(TEST ${registered_tests} APPEND PROPERTY LABELS replay)
if(AIMVAL_REQUIRE_REPLAYS)
    set_property(TEST ${registered_tests} PROPERTY SKIP_RETURN_CODE)
endif()

# Calibration lab: portable, synthetic-only checks; no runtime activation.
find_package(Threads REQUIRED)
function(aimval_calibration_test name)
    add_executable(${name} ${ARGN})
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_include_directories(${name} PRIVATE
        "${PROJECT_SOURCE_DIR}"
        "${PROJECT_SOURCE_DIR}/engine/core/include"
        "${PROJECT_SOURCE_DIR}/engine/input/include"
        "${PROJECT_SOURCE_DIR}/engine/sim/include")
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES LABELS "calibration;replay" TIMEOUT 60)
    add_dependencies(aimval_tests ${name})
endfunction()
aimval_calibration_test(aimval_calibration_contracts_smoke calibration_contracts_smoke.cpp)
aimval_calibration_test(aimval_calibration_mechanics_tests calibration_mechanics_tests.cpp)
aimval_calibration_test(aimval_calibration_telemetry_tests calibration_telemetry_tests.cpp
    ../../engine/input/src/calibration_telemetry.cpp)
target_link_libraries(aimval_calibration_telemetry_tests PRIVATE Threads::Threads)
aimval_calibration_test(aimval_calibration_device_tests calibration_device_tests.cpp)
aimval_calibration_test(aimval_calibration_scenario_tests calibration_scenario_tests.cpp
    ../../engine/sim/src/calibration_scenarios.cpp)

aimval_calibration_test(aimval_calibration_wooting_tests calibration_wooting_tests.cpp
    ../../engine/calibration/wooting/wooting_adapter.cpp)
if(WIN32)
    target_link_libraries(aimval_calibration_wooting_tests PRIVATE hid setupapi)
endif()
aimval_calibration_test(aimval_calibration_history_tests calibration_history_tests.cpp)
aimval_calibration_test(aimval_calibration_replay_tests calibration_replay_tests.cpp)
aimval_calibration_test(aimval_calibration_optimizer_tests calibration_optimizer_tests.cpp)
aimval_calibration_test(aimval_calibration_session_tests calibration_session_tests.cpp)
aimval_calibration_test(aimval_calibration_ui_tests calibration_ui_tests.cpp)
set_tests_properties(aimval_calibration_ui_tests PROPERTIES LABELS "calibration;ui")


if(AIMVAL_HEADLESS)
    return()
endif()

add_executable(aimval_audio_tests audio_tests.cpp ../client/drill_audio.cpp ../client/hush_audio.cpp)
target_link_libraries(aimval_audio_tests PRIVATE doctest::doctest av_sim av_audio)
if(NOT WIN32)
    target_link_libraries(aimval_audio_tests PRIVATE av_platform)
endif()
aimval_shared_test_objects(aimval_audio_tests)
# Four processes share the cases by position, cut where they take about equally long. The last range is
# open, so a new case always runs. Selecting aimval_audio_tests brings the parts in as its fixtures, and it
# does not run (a failure) when one of them fails.
set(audio_part 0)
foreach(range "--first=1;--last=11" "--first=12;--last=20" "--first=21;--last=29" "--first=30")
    math(EXPR audio_part "${audio_part} + 1")
    add_test(NAME aimval_audio_tests_${audio_part} COMMAND aimval_audio_tests ${range})
    set_tests_properties(aimval_audio_tests_${audio_part} PROPERTIES FIXTURES_SETUP audio_parts)
endforeach()
add_test(NAME aimval_audio_tests COMMAND aimval_audio_tests --count)
set_tests_properties(aimval_audio_tests PROPERTIES FIXTURES_REQUIRED audio_parts)
add_executable(aimval_audio_local_skin_tests audio_local_skin_tests.cpp)
target_link_libraries(aimval_audio_local_skin_tests PRIVATE doctest::doctest av_audio)
aimval_shared_test_objects(aimval_audio_local_skin_tests)
add_test(NAME aimval_audio_local_skin_tests COMMAND aimval_audio_local_skin_tests)

find_program(AIMVAL_NODE node REQUIRED)
add_test(NAME aimval_fpgraph_reference
    COMMAND "${AIMVAL_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/render_viewmodel_reference.mjs"
        "$<TARGET_FILE:aimval_tests>"
        "${PROJECT_BINARY_DIR}/../tmp/fpgraph-reference.json" "${PROJECT_SOURCE_DIR}")
set_tests_properties(aimval_fpgraph_reference PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
add_test(NAME aimval_viewmodel_validator
    COMMAND "${AIMVAL_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_viewmodel_packs.mjs" --self-test)
add_test(NAME aimval_viewmodel_packs
    COMMAND "${AIMVAL_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_viewmodel_packs.mjs")
set_tests_properties(aimval_viewmodel_packs PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_test(NAME aimval_rust_pack_tests
    COMMAND "${CARGO_EXECUTABLE}" test --manifest-path "${PROJECT_SOURCE_DIR}/rust/Cargo.toml" -p av_pack ${AV_PACK_FEATURES})
set_tests_properties(aimval_rust_pack_tests PROPERTIES TIMEOUT 300)
add_executable(aimval_import_test
    ../import/main.cpp
    ../import/agent_sources.cpp
)
target_link_libraries(aimval_import_test PRIVATE av_import_inputs av_audio)
target_compile_definitions(aimval_import_test PRIVATE AIMVAL_TEST_WATCH_OVERRIDES=1)

if(WIN32)
    add_executable(aimval_installer_tests installer_tests.cpp)
    set_property(TARGET aimval_installer_tests PROPERTY MSVC_RUNTIME_LIBRARY
        "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_libraries(aimval_installer_tests PRIVATE av_installer_common av_distribution av_platform
        nlohmann_json::nlohmann_json ws2_32)
    # The openVaim cases sign their own manifests.
    FetchContent_GetProperties(monocypher)
    target_include_directories(aimval_installer_tests PRIVATE
        "${monocypher_SOURCE_DIR}/src" "${monocypher_SOURCE_DIR}/src/optional")
    target_compile_definitions(aimval_installer_tests PRIVATE AIMVAL_TEST_WATCH_OVERRIDES=1)
    add_test(NAME aimval_installer_coexistence
        COMMAND aimval_installer_tests --test-coexistence "$<TARGET_FILE:aimval_import_test>")
    set_tests_properties(aimval_installer_coexistence
        PROPERTIES RESOURCE_LOCK aimval_installer_processes RUN_SERIAL TRUE TIMEOUT 15)
endif()


# Asset-free render multithreading contracts, also in headless builds.
add_subdirectory(render_mt)
add_dependencies(aimval_tests aimval_render_mt_contract_tests)
