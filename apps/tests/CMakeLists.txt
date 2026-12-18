find_package(doctest CONFIG REQUIRED)
find_package(ZLIB REQUIRED)

add_executable(aimval_tests
    core_tests.cpp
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
    sim_playlist_tests.cpp
    sim_studio_tests.cpp
    sim_drill_tests.cpp
    sim_drill_move_dodge_tests.cpp
    sim_drill_trace.cpp
    sim_route_planner_tests.cpp
    sim_abilities.cpp
    sim_ability_trace.cpp
    net_moves.cpp
    duel_round.cpp
    duel_smokes.cpp
    net_duel.cpp
    net_movement_snapshot.cpp
    net_rewind.cpp
    net_arena.cpp
    net_rooms.cpp
    net_transport.cpp
)
# Allow the trace entry point to dispatch normal doctest invocations.
set_property(SOURCE core_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_doctest_main)
set_property(SOURCE sim_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_movement_main)
set_property(SOURCE sim_weapon_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=aimval_weapon_main)
target_link_libraries(aimval_tests PRIVATE doctest::doctest av_sim av_core av_net unofficial::sqlite3::sqlite3)
# The Debug Arena tests (Rooms with several pods) used about 900 KB of the default 1 MB stack on dev; AV19 smokes pushed them over.
if(MSVC)
    target_link_options(aimval_tests PRIVATE /STACK:8388608)
endif()
target_include_directories(aimval_tests PRIVATE ../../engine/sim/src ../client ../../apps/installer_common)
target_sources(aimval_tests PRIVATE launcher_notes_tests.cpp)
if(NOT AIMVAL_HEADLESS)
    target_sources(aimval_tests PRIVATE workshop_tests.cpp)
    set_property(SOURCE sim_trace.cpp APPEND PROPERTY COMPILE_DEFINITIONS AV_TEST_RENDERER)
    target_sources(aimval_tests PRIVATE discord_presence_tests.cpp)
    target_sources(aimval_tests PRIVATE ui_rml_tests.cpp)
    target_link_libraries(aimval_tests PRIVATE av_ui)
    target_sources(aimval_tests PRIVATE
        ui_rml_screens2_tests.cpp
        loading_motion_tests.cpp
        ../../game/screens/i18n.cpp
        ../../game/screens/ui_preferences.cpp
        ../../game/screens/sens_tools.cpp
        ../../game/screens/valorant_preview.cpp
        ../../game/screens/collection_catalog.cpp
    )
    target_include_directories(aimval_tests PRIVATE ../../game/screens ../client)
    target_sources(aimval_tests PRIVATE ui_settings_tests.cpp)
    target_sources(aimval_tests PRIVATE update_notify_tests.cpp)
    target_sources(aimval_tests PRIVATE online_launch_tests.cpp)
    target_link_libraries(aimval_tests PRIVATE av_player_settings)
    target_sources(aimval_tests PRIVATE
        assets_image_tests.cpp
        assets_pack_tests.cpp
        assets_scene_tests.cpp
        ${AV_IMPORT_INPUTS}
        input_tests.cpp
        latency_tests.cpp
        server_tests.cpp
        ../server/map_cache.cpp
        render_free_camera_tests.cpp
        alloc_probe_tests.cpp
        render_pvs_tests.cpp
        render_agent_tests.cpp
        render_agent_combat_tests.cpp
        render_viewmodel_tests.cpp
        sim_ads_spray.cpp
        render_viewmodel_crosshair_tests.cpp
        ../client/map_session.cpp
    )
    if(AIMVAL_PRIVATE)
        aimval_resolve(AV_PRIVATE_RENDER_TESTS
            apps/tests/render_vfx_tests.cpp
            apps/tests/render_video_tests.cpp
            apps/tests/smoke_effect_tests.cpp)
        target_sources(aimval_tests PRIVATE ${AV_PRIVATE_RENDER_TESTS})
    else()
        target_sources(aimval_tests PRIVATE render_fallback_tests.cpp)
    endif()
    target_include_directories(aimval_tests PRIVATE ../import ../client)
    find_package(imgui CONFIG REQUIRED)
    target_link_libraries(aimval_tests PRIVATE ZLIB::ZLIB av_assets av_input av_latency av_render
        imgui::imgui meshoptimizer::meshoptimizer zstd::libzstd d3d11)
    target_sources(aimval_tests PRIVATE playfix_tests.cpp ../client/drill_session.cpp
        ../client/impact_emitters.cpp impact_emitters_tests.cpp
        ../client/drill_audio.cpp ../client/drill_draw.cpp ${AV_SMOKE_DRAW} ../client/contrail_vfx.cpp ../client/bladestorm_vfx.cpp ../client/flash_fx.cpp
        ../client/raze_vfx.cpp raze_vfx_tests.cpp
        ../../game/screens/creator_map.cpp
        creator_map_tests.cpp ../../game/screens/creator_detailed.cpp player_data_tests.cpp)
    find_package(LibJuice CONFIG REQUIRED)
    target_link_libraries(aimval_tests PRIVATE LibJuice::LibJuice)
    target_sources(aimval_tests PRIVATE mode_presentation_tests.cpp quick_host_tests.cpp
        ../client/online_session.cpp ../client/quick_host_process.cpp ../client/quick_host_session.cpp
        ../client/ingame_hud.cpp ../client/ability_screen_fx.cpp death_camera_tests.cpp ../client/death_camera.cpp killfeed_tests.cpp lobby_chat_tests.cpp
        ../client/duel_announcer.cpp ../client/kill_banner.cpp kill_banner_tests.cpp)
    target_link_libraries(aimval_tests PRIVATE av_audio windowscodecs ole32 winhttp wintrust crypt32 advapi32 d3dcompiler)
    target_compile_definitions(aimval_tests PRIVATE AV_QUICK_HOST_VERSION="${AV_QUICK_HOST_VERSION}")
    add_custom_target(aimval_tests_copy_quick_host
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "$<TARGET_FILE_DIR:aimval_quick_host>"
            "$<TARGET_FILE_DIR:aimval_tests>"
        DEPENDS aimval_quick_host
        VERBATIM
    )
    target_include_directories(aimval_tests PRIVATE "${PROJECT_BINARY_DIR}/apps/quick_host")
    add_dependencies(aimval_tests quick_host_digest aimval_tests_copy_quick_host)
    if(AIMVAL_ALLOC_PROBE)
        target_sources(aimval_tests PRIVATE ../client/alloc_probe.cpp)
        target_compile_definitions(aimval_tests PRIVATE AIMVAL_ALLOC_PROBE)
    endif()
endif()
target_compile_definitions(aimval_tests PRIVATE
    AV_TEST_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
    AV_TEST_SCRATCH="${PROJECT_SOURCE_DIR}/build/tmp/aimval-tests-${CMAKE_BUILD_TYPE}"
    AV_TEST_SOURCE="${PROJECT_SOURCE_DIR}"
    AV_UPSTREAM_DIR="${PROJECT_SOURCE_DIR}/.upstream/open-aim"
)
add_test(NAME aimval_tests COMMAND aimval_tests --duration)
add_test(NAME aimval_net_movement_snapshot_property
    COMMAND aimval_tests "--test-case=Movement snapshot property round trips")
set_tests_properties(aimval_net_movement_snapshot_property PROPERTIES LABELS slow)
add_test(NAME aimval_playlist_fixture COMMAND aimval_tests "--test-case=Playlist capture fixture")
set_tests_properties(aimval_tests aimval_playlist_fixture PROPERTIES RESOURCE_LOCK playlist_fixture)
if(NOT AIMVAL_HEADLESS)
    add_test(NAME aimval_valorant_file_share
        COMMAND aimval_tests --test-case=VALORANT*settings*file*sharing*)
    add_test(NAME aimval_raw_input_focus_release
        COMMAND aimval_tests --test-case=Raw*input*releases*mouse*clipping*)
    if(AIMVAL_PRIVATE)
        add_test(NAME aimval_shadow_rendering
            COMMAND aimval_tests "--test-case=Map*shadow*shaders*,Map*VFX*cards*,Map*without*visual*sidecar*,Shadow*cascade*projections*,Arena*SSAO*,Agent*shadow*config*,Agent*enemy*highlight*")
    endif()
    add_test(NAME aimval_online_launch COMMAND aimval_tests --test-case=online_launch)
    add_test(NAME aimval_mode_presentation COMMAND aimval_tests --test-case=mode_presentation)
    add_test(NAME aimval_death_camera COMMAND aimval_tests --test-case=*Death*camera*)
endif()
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
target_compile_definitions(aimval_drills PRIVATE AV_TEST_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")

add_test(NAME aimval_net_simulator COMMAND aimval_netbot --simulate)
set_tests_properties(aimval_net_simulator PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    SKIP_RETURN_CODE 77 RESOURCE_LOCK map_terrain LABELS slow)

find_program(CARGO_EXECUTABLE cargo REQUIRED)
add_test(NAME aimval_rust_net_codec_tests
    COMMAND "${CARGO_EXECUTABLE}" test --locked --manifest-path "${PROJECT_SOURCE_DIR}/rust/av_net_codec/Cargo.toml")
set_tests_properties(aimval_rust_net_codec_tests PROPERTIES TIMEOUT 60)

# Both platforms replay the same checked-in traces. A validation build must
# fail when the map or drill data needed to exercise those traces is missing.
option(AIMVAL_REQUIRE_REPLAYS "Treat missing replay fixtures as failures" OFF)
get_property(registered_tests DIRECTORY PROPERTY TESTS)
list(FILTER registered_tests INCLUDE REGEX "^aimval_(trace_.*|shot_.*|drill_traces|ability_traces|net_simulator)$")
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

add_executable(aimval_audio_tests audio_tests.cpp ../client/drill_audio.cpp)
target_link_libraries(aimval_audio_tests PRIVATE doctest::doctest av_sim av_audio)
target_compile_definitions(aimval_audio_tests PRIVATE AV_TEST_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME aimval_audio_tests COMMAND aimval_audio_tests)
add_executable(aimval_audio_local_skin_tests audio_local_skin_tests.cpp)
target_link_libraries(aimval_audio_local_skin_tests PRIVATE doctest::doctest av_audio)
target_compile_definitions(aimval_audio_local_skin_tests PRIVATE
    AV_TEST_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME aimval_audio_local_skin_tests COMMAND aimval_audio_local_skin_tests)

find_program(AIMVAL_NODE node REQUIRED)
add_test(NAME aimval_workshop_service
    COMMAND "${AIMVAL_NODE}" --test
        "${PROJECT_SOURCE_DIR}/services/workshop/test/workshop.test.js")
add_test(NAME aimval_lobby_service
    COMMAND "${AIMVAL_NODE}" --test
        "${PROJECT_SOURCE_DIR}/services/lobby/test/lobby.test.js")
set_tests_properties(aimval_workshop_service aimval_lobby_service PROPERTIES TIMEOUT 60)
if(EXISTS "${PROJECT_SOURCE_DIR}/tools/studio/verify-upstream.mjs")
    add_test(NAME aimval_studio_upstream
        COMMAND "${AIMVAL_NODE}" "${PROJECT_SOURCE_DIR}/tools/studio/verify-upstream.mjs"
            --fixtures "${PROJECT_SOURCE_DIR}/apps/tests/fixtures/studio"
            --aimval-drills $<TARGET_FILE:aimval_drills>)
    set_tests_properties(aimval_studio_upstream PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()
if(EXISTS "${PROJECT_SOURCE_DIR}/tools/studio/roundtrip.mjs")
    add_test(NAME aimval_studio_roundtrip
        COMMAND "${AIMVAL_NODE}" "${PROJECT_SOURCE_DIR}/tools/studio/roundtrip.mjs"
            --aimval-drills $<TARGET_FILE:aimval_drills>)
    set_tests_properties(aimval_studio_roundtrip PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
add_test(NAME aimval_fpgraph_reference
    COMMAND "${AIMVAL_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/render_viewmodel_reference.mjs"
        "$<TARGET_FILE:aimval_tests>"
        "${PROJECT_BINARY_DIR}/../tmp/fpgraph-reference.json" "${PROJECT_SOURCE_DIR}")
set_tests_properties(aimval_fpgraph_reference PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(EXISTS "${PROJECT_SOURCE_DIR}/tools/skins/lib/viewmodel-pack.cjs")
    add_test(NAME aimval_viewmodel_packs
        COMMAND "${AIMVAL_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_viewmodel_packs.mjs")
    set_tests_properties(aimval_viewmodel_packs PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
add_test(NAME aimval_rust_pack_tests
    COMMAND "${CARGO_EXECUTABLE}" test --manifest-path "${PROJECT_SOURCE_DIR}/rust/Cargo.toml" -p av_pack ${AV_PACK_FEATURES})
set_tests_properties(aimval_rust_pack_tests PROPERTIES TIMEOUT 60)
add_executable(aimval_import_test
    ../import/main.cpp
    ../import/agent_sources.cpp
    ${AV_IMPORT_INPUTS}
)
target_include_directories(aimval_import_test PRIVATE ../import)
target_link_libraries(aimval_import_test PRIVATE ZLIB::ZLIB av_assets av_core av_platform av_audio av_render)
target_compile_definitions(aimval_import_test PRIVATE AIMVAL_TEST_WATCH_OVERRIDES=1)

add_executable(aimval_installer_tests installer_tests.cpp)
set_property(TARGET aimval_installer_tests PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(aimval_installer_tests PRIVATE av_installer_common av_distribution av_platform)
target_compile_definitions(aimval_installer_tests PRIVATE AIMVAL_TEST_WATCH_OVERRIDES=1)
if(EXISTS "${PROJECT_SOURCE_DIR}/tools/release/test-installer.mjs")
    add_test(NAME aimval_installer_tests
        COMMAND "${AIMVAL_NODE}" "${PROJECT_SOURCE_DIR}/tools/release/test-installer.mjs"
            "$<TARGET_FILE:aimval_installer_tests>" "${PROJECT_SOURCE_DIR}/build/tmp")
    set_tests_properties(aimval_installer_tests PROPERTIES TIMEOUT 60)
    set_tests_properties(aimval_installer_tests
        PROPERTIES RESOURCE_LOCK aimval_installer_processes RUN_SERIAL TRUE)
endif()
add_test(NAME aimval_installer_coexistence
    COMMAND aimval_installer_tests --test-coexistence "$<TARGET_FILE:aimval_import_test>")
set_tests_properties(aimval_installer_coexistence
    PROPERTIES RESOURCE_LOCK aimval_installer_processes RUN_SERIAL TRUE TIMEOUT 15)

if(AIMVAL_PRIVATE)
    aimval_resolve(AV_PROBE_TEST apps/tests/spatial_lighting_probe_standalone.cpp)
    add_executable(aimval_spatial_lighting_probe_test ${AV_PROBE_TEST})
    target_include_directories(aimval_spatial_lighting_probe_test PRIVATE
        "${PROJECT_SOURCE_DIR}/private/engine/render/include")
    if(MSVC)
        target_compile_options(aimval_spatial_lighting_probe_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(aimval_spatial_lighting_probe_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME aimval_spatial_lighting_probe_test COMMAND aimval_spatial_lighting_probe_test)
endif()

# Asset-free render multithreading contracts, also in headless builds.
add_subdirectory(render_mt)
add_dependencies(aimval_tests aimval_render_mt_contract_tests)
