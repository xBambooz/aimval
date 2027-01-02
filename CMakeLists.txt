cmake_minimum_required(VERSION 3.25)

# Populate pinned dependencies directly instead of configuring three extra Ninja builds.
if(POLICY CMP0168)
    cmake_policy(SET CMP0168 NEW)
endif()

option(AIMVAL_TRACY "Enable Tracy CPU profiling" OFF)
option(AIMVAL_ALLOC_PROBE "Enable opt-in benchmark allocation probe" OFF)
if("tracy" IN_LIST VCPKG_MANIFEST_FEATURES)
    set(AIMVAL_TRACY ON)
endif()
if(AIMVAL_TRACY AND NOT "tracy" IN_LIST VCPKG_MANIFEST_FEATURES)
    list(APPEND VCPKG_MANIFEST_FEATURES "tracy")
endif()

project(AimVal LANGUAGES CXX)

function(aimval_resolve out)
    set(paths)
    foreach(path IN LISTS ARGN)
        list(APPEND paths "${PROJECT_SOURCE_DIR}/${path}")
    endforeach()
    set(${out} "${paths}" PARENT_SCOPE)
endfunction()

include_directories("${PROJECT_SOURCE_DIR}")

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" av_product_manifest)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json")
string(JSON AV_PRODUCT_VERSION GET "${av_product_manifest}" version-string)
string(REPLACE "." ";" av_version_parts "${AV_PRODUCT_VERSION}")
list(LENGTH av_version_parts av_version_count)
if(av_version_count LESS 2 OR av_version_count GREATER 4)
    message(FATAL_ERROR "vcpkg.json version-string must have 2 to 4 numeric components")
endif()
set(AV_PRODUCT_VERSION_QUAD "${av_version_parts}")
while(av_version_count LESS 4)
    list(APPEND AV_PRODUCT_VERSION_QUAD 0)
    math(EXPR av_version_count "${av_version_count} + 1")
endwhile()
list(GET AV_PRODUCT_VERSION_QUAD 0 av_version_major)
list(GET AV_PRODUCT_VERSION_QUAD 1 av_version_minor)
list(GET AV_PRODUCT_VERSION_QUAD 2 av_version_patch)
list(GET AV_PRODUCT_VERSION_QUAD 3 av_version_build)
foreach(part IN ITEMS av_version_major av_version_minor av_version_patch av_version_build)
    if(NOT "${${part}}" MATCHES "^[0-9]+$")
        message(FATAL_ERROR "vcpkg.json version-string components must be numeric")
    endif()
endforeach()
set(AV_PRODUCT_VERSION_QUAD "${av_version_major}.${av_version_minor}.${av_version_patch}.${av_version_build}")
set(AV_PRODUCT_VERSION_CSV "${av_version_major},${av_version_minor},${av_version_patch},${av_version_build}")

function(aimval_windows_resources target description internal_name original_filename manifest_name)
    set(AV_MANIFEST_NAME "${manifest_name}")
    configure_file("${PROJECT_SOURCE_DIR}/apps/common/aimval.manifest.in"
        "${CMAKE_CURRENT_BINARY_DIR}/${target}.manifest" @ONLY)
    target_sources(${target} PRIVATE
        "${PROJECT_SOURCE_DIR}/apps/common/aimval.rc"
        "${CMAKE_CURRENT_BINARY_DIR}/${target}.manifest")
    target_compile_definitions(${target} PRIVATE
        "AIMVAL_RC_DESCRIPTION=\"${description}\""
        "AIMVAL_RC_INTERNAL_NAME=\"${internal_name}\""
        "AIMVAL_RC_ORIGINAL_FILENAME=\"${original_filename}\""
        "AIMVAL_RC_VERSION_CSV=${AV_PRODUCT_VERSION_CSV}"
        "AIMVAL_RC_VERSION_STRING=\"${AV_PRODUCT_VERSION}\"")
endfunction()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    # /fp:precise is the MSVC default and does not contract a * b + c into FMA.
    add_compile_options(/utf-8 /fp:precise)
    # Same code gives the same bytes, so a relink alone never reships a program or rechecks its output.
    add_link_options($<$<CONFIG:Release>:/Brepro>)
else()
    # Replays must match bit for bit between the Windows client and the Linux server.
    add_compile_options(-ffp-contract=off)
endif()

option(AIMVAL_PRIVATE "Build proprietary AIMVAL features" OFF)
if(AIMVAL_PRIVATE)
    message(FATAL_ERROR "AIMVAL_PRIVATE is unavailable in the public client source")
endif()
option(AIMVAL_HEADLESS "Build only core, simulation and networking" OFF)
set(AIMVAL_LINUX_CLIENT OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT AIMVAL_HEADLESS)
    set(AIMVAL_LINUX_CLIENT ON)
endif()

# Use MSVC whole-program optimization for supported Windows Release client builds.
# Ordinary unsupported configurations stay unchanged; explicit experiments are strict.
set(AIMVAL_MSVC_OPT_PROFILE "auto" CACHE STRING "MSVC optimization: auto, off, ipo, pgo-train, pgo-use")
set_property(CACHE AIMVAL_MSVC_OPT_PROFILE PROPERTY STRINGS auto off ipo pgo-train pgo-use)
if(NOT AIMVAL_MSVC_OPT_PROFILE MATCHES "^(auto|off|ipo|pgo-train|pgo-use)$")
    message(FATAL_ERROR "Invalid AIMVAL_MSVC_OPT_PROFILE: ${AIMVAL_MSVC_OPT_PROFILE}")
endif()
set(av_msvc_ipo_enabled OFF)
if(NOT AIMVAL_MSVC_OPT_PROFILE STREQUAL "off")
    if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
        AND CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT AIMVAL_HEADLESS)
        include(CheckIPOSupported)
        check_ipo_supported(RESULT av_ipo_supported OUTPUT av_ipo_error LANGUAGES CXX)
        if(av_ipo_supported)
            set(av_msvc_ipo_enabled ON)
        elseif(AIMVAL_MSVC_OPT_PROFILE STREQUAL "auto")
            message(WARNING "MSVC IPO unavailable; continuing with normal Release flags: ${av_ipo_error}")
        else()
            message(FATAL_ERROR "MSVC IPO unavailable: ${av_ipo_error}")
        endif()
    elseif(NOT AIMVAL_MSVC_OPT_PROFILE STREQUAL "auto")
        message(FATAL_ERROR "AIMVAL_MSVC_OPT_PROFILE requires a native MSVC Windows Release client build")
    endif()
endif()
if(av_msvc_ipo_enabled)
    message(STATUS "AimVal MSVC whole-program optimization enabled (${AIMVAL_MSVC_OPT_PROFILE})")
endif()
if(AIMVAL_MSVC_OPT_PROFILE MATCHES "^pgo-(train|use)$")
    set(av_pgo_dir "${CMAKE_BINARY_DIR}/pgo")
    set(av_pgd "${av_pgo_dir}/aimval.pgd")
    file(MAKE_DIRECTORY "${av_pgo_dir}")
    if(AIMVAL_MSVC_OPT_PROFILE STREQUAL "pgo-use")
        file(GLOB av_pgc "${av_pgo_dir}/aimval*.pgc")
        if(NOT EXISTS "${av_pgd}" OR NOT av_pgc)
            message(FATAL_ERROR "PGO training data missing. Build release-pgo-train and run training before release-pgo-use.")
        endif()
    endif()
endif()

# sccache cannot cache a shared /Zi PDB, so Debug uses /Z7 (CMP0141 Embedded).
find_program(AIMVAL_SCCACHE NAMES sccache
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.tools/sccache-v0.21.0-x86_64-pc-windows-msvc")
if(AIMVAL_SCCACHE)
    if(POLICY CMP0141)
        cmake_policy(SET CMP0141 NEW)
    endif()
    # Force preprocessing before cache lookup. Direct mode reused objects across
    # worktrees with different headers, causing incompatible simulation layouts.
    set(CMAKE_C_COMPILER_LAUNCHER "${CMAKE_COMMAND}" -E env SCCACHE_DIRECT=false)
    if(MSVC)
        # Normalize the external include flag. Keep source paths in __FILE__
        # and path-valued test definitions in the preprocessed cache key.
        # Debug objects contain local paths even without __FILE__.
        list(APPEND CMAKE_C_COMPILER_LAUNCHER "SCCACHE_BASEDIRS=${VCPKG_INSTALLED_DIR}"
            "$<IF:$<CONFIG:Release>,--,SCCACHE_C_CUSTOM_CACHE_BUSTER=${CMAKE_BINARY_DIR}>")
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug>:Embedded>")
    endif()
    list(APPEND CMAKE_C_COMPILER_LAUNCHER "${AIMVAL_SCCACHE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_C_COMPILER_LAUNCHER}")
    message(STATUS "sccache found: ${AIMVAL_SCCACHE}")
endif()


function(aimval_module name directory)
    add_library(av_${name} STATIC "${directory}/src/module.cpp")
    target_include_directories(av_${name} PUBLIC "${directory}/include")
    if(ARGN)
        target_link_libraries(av_${name} PRIVATE ${ARGN})
    endif()
endfunction()

find_package(fastgltf CONFIG REQUIRED)
find_package(meshoptimizer CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(simdjson CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

add_library(av_core STATIC
    engine/core/src/assert.cpp
    engine/core/src/clock.cpp
    engine/core/src/file_layers.cpp
    engine/core/src/glb.cpp
    engine/core/src/json.cpp
    engine/core/src/log.cpp
    engine/core/src/rng.cpp
)
target_include_directories(av_core PUBLIC engine/core/include)
target_link_libraries(av_core PUBLIC glm::glm nlohmann_json::nlohmann_json simdjson::simdjson)
set(map_decor_collision_file "${CMAKE_CURRENT_SOURCE_DIR}/data/map_decor_collision.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${map_decor_collision_file}")
file(READ "${map_decor_collision_file}" map_decor_collision)
string(REPLACE "\n" "\n)AimValJson\"\nR\"AimValJson(" map_decor_collision "${map_decor_collision}")
set(map_walk_file "${CMAKE_CURRENT_SOURCE_DIR}/data/map_walk.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${map_walk_file}")
file(READ "${map_walk_file}" map_walk)
string(REPLACE "\n" "\n)AimValJson\"\nR\"AimValJson(" map_walk "${map_walk}")
set(map_volumes_file "${CMAKE_CURRENT_SOURCE_DIR}/data/map_volumes.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${map_volumes_file}")
file(READ "${map_volumes_file}" map_volumes)
string(REPLACE "\n" "\n)AimValJson\"\nR\"AimValJson(" map_volumes "${map_volumes}")
configure_file(engine/sim/decor_collision_data.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/decor_collision_data.hpp" @ONLY)
set(step_materials_file "${CMAKE_CURRENT_SOURCE_DIR}/data/footstep-materials.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${step_materials_file}")
file(READ "${step_materials_file}" step_materials_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," step_materials_hex "${step_materials_hex}")
configure_file(engine/sim/step_material_data.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/step_material_data.hpp" @ONLY)

aimval_module(sim engine/sim av_core)
target_include_directories(av_sim PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_sources(av_sim PRIVATE
    engine/sim/src/collision.cpp
    engine/sim/src/doors.cpp
    engine/sim/src/map_collision.cpp
    engine/sim/src/step_surface_map.cpp
    engine/sim/src/route_planner.cpp
)
target_sources(av_sim PRIVATE engine/sim/src/movement.cpp engine/sim/src/movement_rules.cpp)
target_sources(av_sim PRIVATE
    engine/sim/src/weapons.cpp engine/sim/src/weapon_rules.cpp engine/sim/src/weapon_spray.cpp)
target_sources(av_sim PRIVATE engine/sim/src/hitscan.cpp engine/sim/src/projectile_world.cpp engine/sim/src/throws.cpp)
target_sources(av_sim PRIVATE engine/sim/src/drill_body.cpp engine/sim/src/buy_menu.cpp)
target_sources(av_sim PRIVATE engine/sim/src/abilities.cpp engine/sim/src/hush.cpp
    engine/sim/src/ability_hands.cpp)
target_sources(av_sim PRIVATE
    engine/sim/src/drill_behavior.cpp
    engine/sim/src/drill_bot_effects.cpp
    engine/sim/src/drill_blocks.cpp
    engine/sim/src/drill_flash.cpp
    engine/sim/src/drill_ground.cpp
    engine/sim/src/drill_history.cpp
    engine/sim/src/drill_hunter.cpp
    engine/sim/src/lobby_data.cpp
    engine/sim/src/playlist.cpp
    engine/sim/src/drill_rank.cpp
    engine/sim/src/drill_round.cpp
    engine/sim/src/drill_shuffle.cpp
    engine/sim/src/drill_shooter.cpp
    engine/sim/src/drill_spawn.cpp
    engine/sim/src/drill_special.cpp
)
target_sources(av_sim PRIVATE engine/sim/src/terrain_art.cpp engine/sim/src/terrain_load.cpp)
target_link_libraries(av_sim PUBLIC glm::glm PRIVATE fastgltf::fastgltf meshoptimizer::meshoptimizer)
target_link_libraries(av_sim PRIVATE unofficial::sqlite3::sqlite3)
target_sources(av_sim PRIVATE
    engine/sim/src/scene_doc.cpp
    engine/sim/src/scene_doc_json.cpp
)
target_sources(av_sim PRIVATE
    engine/sim/src/studio_model.cpp
    engine/sim/src/studio_compile.cpp
    engine/sim/src/studio_copycat.cpp
    engine/sim/src/studio_export.cpp
)
find_package(xxHash CONFIG REQUIRED)
find_program(CARGO_EXECUTABLE cargo REQUIRED)
if(DEFINED ENV{CARGO_TARGET_DIR} AND NOT "$ENV{CARGO_TARGET_DIR}" STREQUAL "")
    set(AV_RUST_TARGET_DIR "$ENV{CARGO_TARGET_DIR}")
else()
    set(AV_RUST_TARGET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rust/target")
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(AV_RUST_PROFILE "debug")
    set(AV_RUST_CARGO_FLAGS "")
else()
    set(AV_RUST_PROFILE "release")
    set(AV_RUST_CARGO_FLAGS "--release")
endif()
if(WIN32)
    set(AV_PACK_RUST_LIB "${AV_RUST_TARGET_DIR}/${AV_RUST_PROFILE}/av_pack.lib")
else()
    set(AV_PACK_RUST_LIB "${AV_RUST_TARGET_DIR}/${AV_RUST_PROFILE}/libav_pack.a")
endif()
file(GLOB_RECURSE AV_PACK_RUST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.lock"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/av_pack/Cargo.toml"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/av_pack/src/*.rs"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/av_pack/include/*.h"
)
add_custom_command(
    OUTPUT "${AV_PACK_RUST_LIB}"
    COMMAND "${CARGO_EXECUTABLE}" build --locked --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml"
        --target-dir "${AV_RUST_TARGET_DIR}" -p av_pack ${AV_RUST_CARGO_FLAGS} ${AV_PACK_FEATURES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/rust"
    DEPENDS ${AV_PACK_RUST_SOURCES}
    COMMENT "Building Rust static library av_pack (${AV_RUST_PROFILE})"
    VERBATIM
)
add_custom_target(av_pack_rs_build DEPENDS "${AV_PACK_RUST_LIB}")
add_library(av_pack_rs STATIC IMPORTED GLOBAL)
set_target_properties(av_pack_rs PROPERTIES IMPORTED_LOCATION "${AV_PACK_RUST_LIB}")
add_dependencies(av_pack_rs av_pack_rs_build)
add_library(av_asset_pack STATIC engine/assets/src/pack.cpp)
target_include_directories(av_asset_pack PUBLIC engine/assets/include
    "${PROJECT_SOURCE_DIR}/rust/av_pack/include")
target_link_libraries(av_asset_pack PUBLIC av_core PRIVATE xxHash::xxhash av_pack_rs)
if(WIN32)
    target_link_libraries(av_asset_pack PRIVATE kernel32 ntdll userenv ws2_32 dbghelp synchronization)
endif()
add_library(av_agent_rig STATIC engine/render/agents/agent_data.cpp)
target_link_libraries(av_agent_rig PUBLIC av_asset_pack)

aimval_module(net engine/net av_core)
add_subdirectory(engine/net)

if(NOT AIMVAL_HEADLESS)
    if(AIMVAL_LINUX_CLIENT)
        include(engine/platform/linux/platform.cmake)
    else()
        aimval_module(platform engine/platform av_core)
        aimval_module(input engine/input av_core)
        target_link_libraries(av_input PUBLIC av_platform PRIVATE comctl32)
    endif()
    aimval_module(assets engine/assets av_core fastgltf::fastgltf meshoptimizer::meshoptimizer)
    find_package(basisu CONFIG REQUIRED)
    find_package(libavif CONFIG REQUIRED)
    find_package(Stb REQUIRED)
    find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED)
    aimval_module(audio engine/audio)
    target_sources(av_audio PRIVATE engine/audio/src/mixer.cpp)
    target_sources(av_audio PRIVATE engine/audio/src/bank.cpp)
    target_include_directories(av_audio SYSTEM PRIVATE ${MINIAUDIO_INCLUDE_DIR} ${Stb_INCLUDE_DIR})
    target_link_libraries(av_audio PUBLIC av_core)
    find_package(WebP CONFIG REQUIRED)
    find_package(zstd CONFIG REQUIRED)
    target_sources(av_assets PRIVATE
        engine/assets/src/basis.cpp
        engine/assets/src/gltf.cpp
        engine/assets/src/image.cpp
        engine/assets/src/scene.cpp
    )
    target_include_directories(av_assets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/rust/av_pack/include")
    target_include_directories(av_assets SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
    target_link_libraries(av_assets PRIVATE basisu::basisu_encoder avif
        WebP::webpdecoder zstd::libzstd av_pack_rs PUBLIC av_asset_pack
    )
    if(WIN32)
        target_link_libraries(av_assets PRIVATE kernel32 ntdll userenv ws2_32 dbghelp synchronization)
    endif()
    find_package(nlohmann_json CONFIG REQUIRED)
    add_executable(av_shader_compiler
        engine/render/shader_compiler.cpp
        engine/render/shader_library.cpp
    )
    target_include_directories(av_shader_compiler PRIVATE engine/render)
    target_compile_definitions(av_shader_compiler PRIVATE AV_SHADER_COMPILER_TOOL)
    target_link_libraries(av_shader_compiler PRIVATE nlohmann_json::nlohmann_json d3dcompiler)

    aimval_resolve(AV_SHADER_MANIFEST engine/render/shaders/manifest.json)
    set(AV_SHADER_DIR "${PROJECT_SOURCE_DIR}/engine/render/shaders")
    set(AV_SHADER_LIB_BIN "${CMAKE_CURRENT_BINARY_DIR}/generated/av_shaders.avsh")
    set(AV_SHADER_LIB_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/shader_library_blob.cpp")
    set(AV_SHADER_LIB_DEP "${CMAKE_CURRENT_BINARY_DIR}/generated/av_shaders.d")
    add_custom_command(
        OUTPUT "${AV_SHADER_LIB_BIN}" "${AV_SHADER_LIB_CPP}"
        COMMAND $<TARGET_FILE:av_shader_compiler>
            --manifest "${AV_SHADER_MANIFEST}"
            --shader-dir "${AV_SHADER_DIR}"
            --out-bin "${AV_SHADER_LIB_BIN}"
            --out-cpp "${AV_SHADER_LIB_CPP}"
            --depfile "${AV_SHADER_LIB_DEP}"
        DEPENDS av_shader_compiler "${AV_SHADER_MANIFEST}"
        DEPFILE "${AV_SHADER_LIB_DEP}"
        COMMENT "Compiling and validating DXBC shader library"
        VERBATIM
    )

    aimval_module(render engine/render av_assets av_platform av_core av_agent_rig meshoptimizer::meshoptimizer)
    aimval_resolve(AV_RENDER_OVERLAYS
        engine/render/src/height_fog.cpp
        engine/render/src/map_vfx.cpp
        engine/render/src/smoke_effect.cpp
        engine/render/viewmodel/naru_kami_fx.cpp
        engine/render/viewmodel/skin_fx.cpp
        engine/render/viewmodel/muzzle.cpp
        engine/render/vfx/descriptor.cpp
        engine/render/vfx/system.cpp
    )
    target_sources(av_render PRIVATE
        ${AV_RENDER_OVERLAYS}
        engine/render/shader_library.cpp
        "${AV_SHADER_LIB_CPP}"
        engine/render/agents/death_clips.cpp
        engine/render/vfx/corpse_puck.cpp
        engine/render/agents/agent_renderer.cpp
        engine/render/agents/kayo_face.cpp
        engine/render/agents/kayo_tints.cpp
        engine/render/agents/ground_shadows.cpp
        engine/render/src/map_data.cpp
        engine/render/src/map_occlusion.cpp
        engine/render/src/map_overlap.cpp
        engine/render/src/map_pvs.cpp
        engine/render/src/map_samples.cpp
        engine/render/src/map_scoreboard.cpp
        engine/render/src/static_map.cpp
        engine/render/src/scene_target.cpp
        engine/render/viewmodel/rig.cpp
        engine/render/viewmodel/ability_montage.cpp
        engine/render/viewmodel/fpgraph.cpp
        engine/render/viewmodel/procedural.cpp
        engine/render/viewmodel/viewmodel.cpp
        engine/render/crosshair.cpp
    )
    target_include_directories(av_render PUBLIC engine/render)
    target_include_directories(av_render PRIVATE engine/render/src engine/render/viewmodel engine/render/vfx)
    target_include_directories(av_render SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
    # Pairs with the pragmas in the file, which keep Debug map loads fast.
    set_source_files_properties(engine/render/src/map_overlap.cpp PROPERTIES
        COMPILE_OPTIONS "$<$<CONFIG:Debug>:/Ob2>")
    target_compile_definitions(av_render PRIVATE
        AV_RENDER_SHADER_DIR="${AV_SHADER_DIR}"
    )
    target_link_libraries(av_render PRIVATE d3d11 dxgi d3dcompiler av_sim PUBLIC xxHash::xxhash)
    if(NOT WIN32)
        target_link_libraries(av_render PUBLIC PkgConfig::TBB)
    endif()
    aimval_module(latency engine/latency av_render av_core)
    add_subdirectory(engine/latency)
    aimval_module(ui engine/ui av_render av_input av_core)
    find_package(RmlUi CONFIG REQUIRED)
    target_sources(av_ui PRIVATE
        engine/ui/src/rml_context.cpp
        engine/ui/src/rml_d3d11.cpp
        engine/ui/src/menu_clip.cpp
        $<IF:$<BOOL:${WIN32}>,engine/ui/src/menu_clip_decoder.cpp,engine/platform/linux/src/menu_clip_decoder.cpp>
    )
    target_compile_definitions(av_ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(av_ui PUBLIC RmlUi::RmlUi PRIVATE av_assets d3d11 d3dcompiler)
    if(WIN32)
        target_link_libraries(av_ui PRIVATE mfplat mfreadwrite mfuuid ole32)
    else()
        target_link_libraries(av_ui PRIVATE PkgConfig::FFMPEG)
    endif()
    aimval_module(game game av_sim av_ui av_render av_audio av_input av_net av_assets av_core)

    add_subdirectory(apps/installer_common)
    if(WIN32)
        if(AIMVAL_KEEP_LAUNCHER)
            add_subdirectory(apps/launcher EXCLUDE_FROM_ALL)
        else()
            add_subdirectory(apps/launcher)
        endif()
        if(AIMVAL_KEEP_SETUP)
            add_subdirectory(apps/setup EXCLUDE_FROM_ALL)
        else()
            add_subdirectory(apps/setup)
        endif()
    else()
        add_subdirectory(apps/launcher)
    endif()
    if(AIMVAL_TRACY)
        find_package(Tracy CONFIG REQUIRED)
    endif()
    aimval_resolve(AV_SMOKE_DRAW apps/client/smoke_draw.cpp)
    aimval_resolve(AV_AGENT_CUES apps/client/hush_world_fx.cpp apps/client/jett_world_fx.cpp
        apps/client/reyna_world_fx.cpp apps/client/neon_world_fx.cpp
        apps/client/raze_world_fx.cpp apps/client/iso_world_fx.cpp
        apps/client/agent_cue_player.cpp)
    add_subdirectory(apps/client)
    if(WIN32)
        set_property(SOURCE apps/common/aimval.rc
            TARGET_DIRECTORY aimval AimValLauncher AimValSetup
            APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/apps/common/aimval.ico")
    endif()
    aimval_resolve(AV_IMPORT_INPUTS apps/import/sources.cpp apps/import/map_ao.cpp apps/import/skin_plan.cpp)
    add_subdirectory(apps/import)
    add_subdirectory(apps/data_tool)
    if(NOT WIN32)
        # The launcher installs the programs it finds next to it.
        set_target_properties(aimval aimval_import aimval-launcher PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
    endif()
endif()

enable_testing()
add_subdirectory(apps/tests)
if(NOT AIMVAL_HEADLESS)
    add_test(NAME av_shader_library_verify
        COMMAND $<TARGET_FILE:av_shader_compiler>
            --verify "${AV_SHADER_LIB_BIN}"
            --manifest "${AV_SHADER_MANIFEST}"
    )
endif()

# Limit profile generation/consumption to the client link. Its first-party static
# dependencies participate in IPO, but imported libraries, Rust, tools, and the
# ordinary toolchain flags remain unchanged; downstream executables link
# IPO objects with LTCG rather than relying on implicit linker restart.
if(av_msvc_ipo_enabled)
    foreach(av_ipo_target IN ITEMS aimval av_core av_sim av_net av_asset_pack
        av_agent_rig av_platform av_input av_assets av_audio av_render av_latency
        av_ui av_game av_player_settings)
        if(TARGET ${av_ipo_target})
            set_property(TARGET ${av_ipo_target} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
            # Avoid relying on cache-tool support for /GL object files.
            set_property(TARGET ${av_ipo_target} PROPERTY CXX_COMPILER_LAUNCHER "")
            get_target_property(av_ipo_type ${av_ipo_target} TYPE)
            if(av_ipo_type STREQUAL "STATIC_LIBRARY")
                target_link_options(${av_ipo_target} INTERFACE
                    $<$<CONFIG:Release>:/LTCG> $<$<CONFIG:Release>:/INCREMENTAL:NO>)
            endif()
        endif()
    endforeach()
    if(AIMVAL_MSVC_OPT_PROFILE STREQUAL "pgo-train")
        target_link_options(aimval PRIVATE "/GENPROFILE:EXACT,PGD=${av_pgd}")
    elseif(AIMVAL_MSVC_OPT_PROFILE STREQUAL "pgo-use")
        # Treat linker warnings (including stale/incompatible profile warnings)
        # as errors instead of silently accepting a non-PGO link.
        target_link_options(aimval PRIVATE "/USEPROFILE:PGD=${av_pgd}" /WX)
        set_property(TARGET aimval APPEND PROPERTY LINK_DEPENDS "${av_pgd}" ${av_pgc})
    endif()
endif()
