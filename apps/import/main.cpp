#include "sources.hpp"
#include "map_pack_audit.hpp"
#include "audio_reference.hpp"
#include "skin_plan.hpp"


#include "av/audio/bank.hpp"
#include "av/core/json.hpp"
#include "av/platform/valorant_running.hpp"
#include "av_pack_ffi.h"

#include <system_error>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string_view>

namespace {

namespace assets = av::assets;
namespace fs = std::filesystem;
using av::import::Inputs;
using av::import::Sources;
using nlohmann::json;
using Clock = std::chrono::steady_clock;

struct ImportDeferred {};

void launcher_progress(unsigned done) {
    std::cout << "AIMVAL_PREPARE " << done << " 6" << std::endl;
}

bool valid_id(std::string_view id)
{
    return av::import::valid_id(id);
}

fs::path find_data_root()
{
    auto path = fs::current_path();
    while (!fs::is_regular_file(path / "data" / "maps.json")) {
        auto parent = path.parent_path();
        if (parent == path || parent.empty()) {
            throw std::runtime_error("cannot find data/maps.json above the working directory");
        }
        path = std::move(parent);
    }
    return path;
}

fs::path require_managed_destination(const fs::path& root, const fs::path& relative)
{
    const auto path = av::managed_asset_destination(root, relative);
    if (!path) throw std::runtime_error("Invalid managed asset destination: " + relative.string());
    return *path;
}

fs::path pack_path(const fs::path& root, std::string_view kind, const std::string& id)
{
    if (!valid_id(id)) {
        throw std::runtime_error("invalid asset ID " + id);
    }
    return require_managed_destination(root, fs::path(kind) / (id + ".pack"));
}

json read_report(const fs::path& path)
{
    return fs::is_regular_file(path) ? av::read_json(path) : json::object();
}

void write_report(const fs::path& root, const fs::path& relative, const json& report)
{
    av::write_managed_asset_file(root, relative, [&](const fs::path& temporary) {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output << report.dump(2) << '\n';
        output.close();
        if (!output) throw std::runtime_error("cannot write " + relative.string());
    });
}

void describe(json& row, assets::SceneCounts counts, const fs::path& path, std::uint64_t key)
{
    if (!row.contains("source_key") || row["source_key"] != key) {
        row = {{"source_key", key}, {"import_ms", nullptr}};
    }
    row["meshes"] = counts.meshes;
    row["nodes"] = counts.nodes;
    row["primitives"] = counts.primitives;
    row["materials"] = counts.materials;
    row["pack_bytes"] = fs::file_size(path);
}

void import(const Inputs& inputs, const fs::path& path, json* row = nullptr,
            [[maybe_unused]] bool release_doors = false)
{
    std::cout << "AIMVAL_FILE " << path.filename().string() << std::endl;
    const auto start = Clock::now();
    const auto source_key = inputs.key();
    const auto key = inputs.pack_key(source_key);
    bool current = assets::pack_is_current(path, key);
    if (current) {
        if (row && inputs.glb &&
            (!row->contains("source_key") || row->at("source_key") != key)) {
            describe(*row, inputs.expected_scene_counts(), path, key);
        }
        std::cout << "Cached " << path.filename().string() << std::endl;
        return;
    }

    av::import::MapTextureDedupStats texture_stats;
    auto pack = inputs.build(source_key, false, row ? &texture_stats : nullptr);
    if (inputs.key() != source_key) {
        throw std::runtime_error("source changed during import of " + path.filename().string());
    }
    pack.source_key = key;
    assets::write_pack(path, pack);
    const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (row) {
        describe(*row, pack.scene.counts(), path, key);
        (*row)["import_ms"] = elapsed;
        (*row)["scene_texture_dedup"] = {{"before", texture_stats.before}, {"after", texture_stats.after},
            {"payload_bytes_before", texture_stats.payload_before}, {"payload_bytes_after", texture_stats.payload_after},
            {"exact_comparisons", texture_stats.comparisons}, {"unindexed_collision_candidates", texture_stats.unindexed}};
        (*row)["verified"] = false;
    }
    std::cout << "Imported " << path.filename().string() << " in "
              << static_cast<std::uint64_t>(elapsed) << " ms" << std::endl;
}

std::set<std::string> pack_ids(const fs::path& folder)
{
    std::set<std::string> ids;
    if (fs::is_directory(folder)) {
        for (const auto& file : fs::directory_iterator(folder)) {
            if (file.is_regular_file() && file.path().extension() == ".pack") {
                ids.insert(file.path().stem().string());
            }
        }
    }
    return ids;
}

void verify(const Inputs& inputs, const fs::path& path, json* row = nullptr,
            [[maybe_unused]] bool release_doors = false)
{
    const auto pack = assets::read_pack(path);
    if (pack.source_key != inputs.pack_key(inputs.key())) {
        throw std::runtime_error(path.string() + ": source hash changed");
    }
    if (inputs.glb) {
        const auto counts = pack.scene.counts();
        if (counts != inputs.expected_scene_counts()) {
            throw std::runtime_error(path.string() + ": scene counts differ from the import sources");
        }
        if (row) {
            describe(*row, counts, path, pack.source_key);
            (*row)["verified"] = true;
        }
    }

    for (const auto& file : inputs.files) {
        // Private builds store map cue files compressed (map_cue_build.inc).
        const bool cue = file.name.ends_with(".cues.json") || file.name.ends_with(".cues.bin");
        const auto name_matches = [&](const auto& entry) {
            return entry.name == file.name || (cue && entry.name == file.name + ".zst");
        };
        const bool present = file.usage ? std::ranges::any_of(pack.images, name_matches)
                                        : std::ranges::any_of(pack.blobs, name_matches);
        if (!present) {
            throw std::runtime_error(path.string() + ": missing pack entry " + file.name);
        }
    }
    for (const auto& blob : inputs.generated) {
        const auto entry = std::ranges::find(pack.blobs, blob.name, &assets::PackedBlob::name);
        if (entry == pack.blobs.end() || entry->bytes != blob.bytes) {
            throw std::runtime_error(path.string() + ": generated entry differs " + blob.name);
        }
    }
    std::cout << "Verified " << path.filename().string() << std::endl;
}

void require_id(const std::string& id)
{
    if (!valid_id(id)) {
        throw std::runtime_error("invalid asset ID " + id);
    }
}

void import_sights(const fs::path& packs, const Sources& sources, const auto& checkpoint)
{
    std::size_t imported = 0;
    for (const auto& id : sources.sights()) {
        checkpoint();
        require_id(id);
        import(sources.sight(id), pack_path(packs, "sights", id));
        ++imported;
    }
    std::cout << "Sight packs: " << imported << " processed\n";
}

bool import_audio_file(const av::audio::Bank& bank, const fs::path& packs, const std::string& reference)
{
    const fs::path relative(reference);
    if (!av::import::valid_audio_reference(reference)) {
        throw std::runtime_error("Invalid audio reference: " + reference);
    }
    const auto source = bank.resolve(reference);
    if (!source) {
        std::cout << "Audio source unavailable: " << reference << '\n';
        return false;
    }
    const auto target = fs::path("audio") / relative;
    const auto destination = require_managed_destination(packs, target);
    const bool ability = reference.starts_with("aim-audio/jett/") ||
                         reference.starts_with("aim-audio/neon/");
    if (*source == destination || (ability && fs::exists(destination))) return false;
    if (fs::is_regular_file(destination) &&
        fs::file_size(*source) == fs::file_size(destination) &&
        assets::read_asset_bytes(*source) == assets::read_asset_bytes(destination)) {
        return false;
    }
    if (ability) {
        fs::create_directories(destination.parent_path());
        return fs::copy_file(*source, destination, fs::copy_options::skip_existing);
    }
    // Staging costs 2 ms per file over 2600 files, and a new file has nothing to replace.
    if (av::copy_new_managed_asset_file(packs, target, *source)) return true;
    av::write_managed_asset_file(packs, target, [&](const fs::path& temporary) {
        fs::copy_file(*source, temporary);
    });
    return true;
}

void import_audio(const fs::path& root, const fs::path& packs, const auto& checkpoint)
{
    const av::audio::Bank bank(root);
    auto references = bank.references();
    const auto doors_path = root / "data/map-doors.json";
    if (fs::is_regular_file(doors_path)) {
        const auto doors = av::read_json(doors_path);
        for (const auto& map : doors.at("maps")) {
            for (const auto& sound : map.value("sounds", nlohmann::json::array())) {
                references.push_back(sound.get<std::string>());
            }
        }
    }
    references.push_back("aim-audio/arcane/manifest.json");
    references.push_back("aim-audio/primordium-vandal/timelines.json");
    for (const auto& manifest : av::audio::Bank::melee_manifests()) {
        references.push_back(manifest);
    }
    unsigned copied = 0;
    for (const auto& reference : references) {
        checkpoint();
        copied += import_audio_file(bank, packs, reference);
    }
    std::cout << "Imported " << copied << " audio files\n";
}

void import_cloudburst(const fs::path& root, const fs::path& packs)
{
    const av::audio::Bank bank(root);
    const auto layers = av::FileLayers::from_content(root);
    for (const auto* name : {"equip-smoke", "smoke-throw", "smoke-flight", "smoke-form", "smoke-loop"}) {
        const std::string path = std::string("aim-audio/jett/") + name + ".wav";
        const auto destination = require_managed_destination(packs, fs::path("audio") / path);
        if (fs::exists(destination)) continue;
        const auto source = bank.resolve(path);
        if (!source) throw std::runtime_error("Missing Cloudburst audio: " + path);
        fs::create_directories(destination.parent_path());
        fs::copy_file(*source, destination, fs::copy_options::skip_existing);
    }
    for (const auto* name : {"puff", "wind"}) {
        const std::string path = std::string("local/jett-smoke/") + name + ".png";
        const auto destination = require_managed_destination(packs, fs::path("effects") / path);
        if (fs::exists(destination)) continue;
        const auto source = layers.resolve(path);
        if (!source) throw std::runtime_error("Missing Cloudburst texture: " + path);
        fs::create_directories(destination.parent_path());
        fs::copy_file(*source, destination, fs::copy_options::skip_existing);
    }
}

void import_skin3p(const fs::path& packs, const Sources& sources, const std::string& id)
{
    if (sources.has_skin3p(id)) {
        import(sources.skin3p(id), pack_path(packs, "agents", "weapon-" + id));
    }
}

bool import_registry_skins(const fs::path& root, const fs::path& packs, const Sources& sources,
                           const auto& checkpoint, const std::set<std::string>& prepared = {})
{
    const auto plan = av::import::plan_registry_skins(root, packs);
    std::size_t imported = 0;
    std::size_t skipped = 0;
    for (const auto& family : plan.families) {
        for (const auto& variant : family.variants) {
            checkpoint();
            require_id(variant.id);
            if (prepared.contains(variant.id)) {
                ++imported;
                continue;
            }
            if (!variant.sources_available) {
                if (variant.pack_exists) {
                    import_skin3p(packs, sources, variant.id);
                    ++imported;
                    std::cout << "Skin pack ready: " << variant.id << '\n';
                } else {
                    ++skipped;
                    std::cout << "Skin sources unavailable: " << variant.id << '\n';
                }
                continue;
            }
            import(sources.viewmodel(variant.id), pack_path(packs, "viewmodels", variant.id));
            import_skin3p(packs, sources, variant.id);
            ++imported;
        }
    }
    std::cout << "Registry skins: " << imported << " processed, " << skipped << " unavailable\n";
    return imported > 0;
}

int run(int argc, char** argv)
{
    const std::string_view command = argc > 1 ? argv[1] : "";
    const bool compressed = command == "--all" && argc >= 3 &&
        std::string_view(argv[argc - 1]) == "--compress-packs";
    const auto args = argc - compressed;
    const bool defer = (command == "--all" || command == "--skins") && args == 3 &&
        std::string_view(argv[2]) == "--defer-for-valorant";
    auto next_scan = Clock::time_point::min();
    const auto checkpoint = [&] {
        const auto now = Clock::now();
        if (defer && now >= next_scan) {
            if (av::valorant_running()) throw ImportDeferred{};
            next_scan = now + std::chrono::milliseconds(250);
        }
    };
    constexpr bool release_door_audit = false;
    const bool takes_id = command == "--map" || command == "--audit-map" || command == "--viewmodel" || command == "--agent";
    const bool takes_dir = command == "--agent-rig";
    if ((!takes_id && !takes_dir && !release_door_audit && command != "--all" && command != "--agents" &&
            command != "--verify" && command != "--audio" && command != "--skins" &&
            command != "--sights" && command != "--cloudburst") ||
        (!defer && args != ((takes_id || takes_dir) ? 3 : 2) && !(takes_dir && args == 4))) {
        std::cerr << "Usage: aimval_import --all | --map <id> | --viewmodel <id> | "
                     "--skins | --sights | --agents | --agent <id> | --agent-rig <dir> [id] | "
                     "--audio | --cloudburst | --verify | --audit-map <id>"
                     "\n";
        return 2;
    }

    checkpoint();
    const auto root = find_data_root();
    const auto packs = av::pack_root(root);
    if (command == "--audit-map") {
        const std::string id(argv[2]);
        require_id(id);
        const auto path = pack_path(packs, "maps", id);
        const auto pack = assets::read_pack(path);
        const auto geo = av::import::audit_map_geometry(pack.scene);
        const auto tex = av::import::plan_map_texture_dedup(pack.scene.textures).stats();
        std::uint64_t images_bytes = 0;
        for (const auto& image : pack.images) images_bytes += av::import::texture_payload_bytes(image.texture);
        const json report{{"map", id}, {"pack_bytes", fs::file_size(path)},
            {"triangle_primitives", geo.triangle_primitives}, {"triangles", geo.triangles},
            {"vertex_slots", geo.vertex_slots}, {"referenced_vertices", geo.referenced_vertices},
            {"unused_vertex_slots", geo.unused_vertices}, {"used_source_materials", geo.used_materials},
            {"max_source_primitives_per_material", geo.max_primitives_per_material},
            {"small_source_primitives_le_32_triangles", geo.small_primitives}, {"unbound_primitives", geo.unbound_primitives},
            {"malformed_primitives", geo.malformed_primitives},
            {"skipped_nontriangle_primitives", geo.skipped_modes},
            {"modeled_source_lru16_misses", geo.cache16_misses}, {"modeled_source_lru32_misses", geo.cache32_misses},
            {"scene_texture_count", tex.before}, {"scene_texture_payload_bytes", tex.payload_before},
            {"candidate_exact_unique_textures", tex.after}, {"candidate_payload_bytes_after", tex.payload_after},
            {"unindexed_collision_candidates", tex.unindexed}, {"named_image_count", pack.images.size()},
            {"named_image_payload_bytes", images_bytes}};
        std::cout << report.dump(2) << '\n';
        return 0;
    }
    // A launcher predating compressed packs can still run this importer during an update.
    const bool shared_install = packs.filename() == "packs" &&
        fs::is_regular_file(packs.parent_path().parent_path().parent_path() / ".aimval-install");
    const bool legacy = command == "--all" && !compressed && shared_install;
    if (legacy) av_pack_use_legacy_output();
    // A failed update or channel switch can still start an older client against these packs.
    constexpr bool release_doors = false;
    const Sources sources(root, !shared_install);
    if (command == "--sights") {
        import_sights(packs, sources, checkpoint);
        return 0;
    }
    if (command == "--cloudburst") {
        import_cloudburst(root, packs);
        return 0;
    }
    if (command == "--audio") {
        import_audio(root, packs, checkpoint);
        return 0;
    }
    if (command == "--agent-rig") {
        const fs::path folder(argv[2]);
        const std::string id = argc > 3 ? argv[3] : "kayo";
        import(sources.staged_agent(folder, id), pack_path(root / "assets-local/content", "agents", id));
        return 0;
    }
    if (command == "--skins") {
        if (import_registry_skins(root, packs, sources, checkpoint)) {
            import_sights(packs, sources, checkpoint);
            import_audio(root, packs, checkpoint);
        }
        return 0;
    }
    if (command == "--agent" || command == "--agents" || command == "--all") {
        if (command == "--all") launcher_progress(0);
        if (command == "--agent") {
            require_id(argv[2]);
        }
        const auto ids = command == "--agent" ? std::set<std::string>{"default", "rig", argv[2]}
                                                : sources.agents();
        if (command == "--agents" && ids.empty()) {
            throw std::runtime_error("Agent bundle is missing; check AIMVAL_UPSTREAM");
        }
        for (const auto& id : ids) {
            checkpoint();
            require_id(id);
            import(sources.agent(id), pack_path(packs, "agents", id));
        }
        if (command != "--all") {
            return 0;
        }
    }
    if (command == "--viewmodel") {
        const std::string id(argv[2]);
        require_id(id);
        import(sources.viewmodel(id), pack_path(packs, "viewmodels", id));
        import_skin3p(packs, sources, id);
        import_sights(packs, sources, checkpoint);
        return 0;
    }

    const bool local_report = packs == root / "content";
    const auto report_root = local_report ? root : packs;
    const fs::path report_relative = local_report ? "build/validation/m2-import.json" : "import-report.json";
    const auto stats_path = require_managed_destination(report_root, report_relative);
    auto report = read_report(stats_path);
    report["pack_version"] = legacy ? 1 : assets::pack_version;
    auto& maps = report["maps"];
    const auto import_map = [&](const std::string& id) {
        const auto inputs = sources.map(id);
        import(inputs, pack_path(packs, "maps", id), &maps[id], release_doors);
    };

    if (command == "--map") {
        const std::string id(argv[2]);
        require_id(id);
        import_map(id);
    } else if (command == "--all") {
        launcher_progress(1);
        import_audio(root, packs, checkpoint);
        import_cloudburst(root, packs);
        launcher_progress(2);
        const auto viewmodel_catalog = root / "data" / "viewmodels.json";
        const auto viewmodels = fs::is_regular_file(viewmodel_catalog)
            ? av::read_json(viewmodel_catalog).get<std::set<std::string>>()
            : sources.viewmodels();
        if (viewmodels.empty()) {
            throw std::runtime_error("viewmodel catalog is empty");
        }
        for (const auto& id : viewmodels) {
            checkpoint();
            require_id(id);
            import(sources.viewmodel(id), pack_path(packs, "viewmodels", id));
            import_skin3p(packs, sources, id);
        }
        launcher_progress(3);
        (void)import_registry_skins(root, packs, sources, checkpoint, viewmodels);
        launcher_progress(4);
        import_sights(packs, sources, checkpoint);
        launcher_progress(5);
        const auto catalog = av::read_json(root / "data" / "maps.json");
        for (const auto& [id, map] : catalog.at("maps").items()) {
            checkpoint();
            require_id(id);
            import_map(id);
        }
        if (const auto waiting = catalog.find("waitingMaps"); waiting != catalog.end()) {
            for (const auto& [id, map] : waiting->items()) {
                checkpoint();
                require_id(id);
                import_map(id);
            }
        }
        launcher_progress(6);
    } else {
        const auto map_ids = pack_ids(packs / "maps");
        const auto model_ids = pack_ids(packs / "viewmodels");
        const auto agent_ids = pack_ids(packs / "agents");
        const auto sight_ids = pack_ids(packs / "sights");
        if (map_ids.empty() && model_ids.empty() && agent_ids.empty() &&
            sight_ids.empty()) {
            throw std::runtime_error("no packs to verify, run aimval_import --all");
        }
        for (const auto& id : map_ids) {
            require_id(id);
            const auto inputs = sources.map(id);
            verify(inputs, pack_path(packs, "maps", id), &maps[id], release_doors);
        }
        for (const auto& id : model_ids) {
            require_id(id);
            verify(sources.viewmodel(id), pack_path(packs, "viewmodels", id));
        }
        for (const auto& id : agent_ids) {
            require_id(id);
            const auto skin = id.starts_with("weapon-") ? id.substr(7) : std::string{};
            if (!skin.empty() && sources.has_skin3p(skin)) {
                verify(sources.skin3p(skin), pack_path(packs, "agents", id));
            } else {
                verify(sources.agent(id), pack_path(packs, "agents", id));
            }
        }
        for (const auto& id : sight_ids) {
            require_id(id);
            verify(sources.sight(id), pack_path(packs, "sights", id));
        }
        std::cout << "Verified " << map_ids.size() << " maps and " << model_ids.size()
                  << " viewmodels and " << agent_ids.size() << " agent packs and "
                  << sight_ids.size() << " sight packs\n";
    }
    checkpoint();
    write_report(report_root, report_relative, report);
    return 0;
}

}

int main(int argc, char** argv)
{
    try {
        // Background disk priority can starve pack writes while the launcher waits for Play.
        if (av::valorant_running() &&
            !SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN)) {
            throw std::system_error(GetLastError(), std::system_category(),
                                    "Set import background mode");
        }
        return run(argc, argv);
    } catch (const ImportDeferred&) {
        std::cerr << "Content import deferred while VALORANT is running.\n";
        return av::valorant_import_deferred;
    } catch (const std::exception& error) {
        std::cerr << "aimval_import: " << error.what() << '\n';
        return 1;
    }
}
