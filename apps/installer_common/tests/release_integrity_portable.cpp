// Standalone portable test, using the real pinned Monocypher manifest verifier.
// Linux fixture uses OpenSSL only to hash synthetic bytes; no shipped dependency.
#include "release_integrity.hpp"

#include <monocypher-ed25519.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unordered_map>

using namespace av::installer;
using Json = nlohmann::json;

namespace {
std::string hex(const unsigned char* data, std::size_t size) {
    std::string result;
    for (std::size_t i = 0; i < size; ++i) {
        result += "0123456789abcdef"[data[i] >> 4];
        result += "0123456789abcdef"[data[i] & 15];
    }
    return result;
}
std::string hash(std::string_view bytes) {
    unsigned char output[EVP_MAX_MD_SIZE];
    unsigned int count{};
    if (!EVP_Digest(bytes.data(), bytes.size(), output, &count, EVP_sha256(), nullptr))
        throw std::runtime_error("SHA-256 failed");
    return hex(output, count);
}
std::string hash_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot open synthetic binary");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || !EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr))
        throw std::runtime_error("SHA-256 initialization failed");
    char buffer[65536];
    while (stream.read(buffer, sizeof(buffer)) || stream.gcount()) {
        if (!EVP_DigestUpdate(context.get(), buffer, static_cast<std::size_t>(stream.gcount())))
            throw std::runtime_error("SHA-256 update failed");
    }
    if (!stream.eof()) throw std::runtime_error("Cannot read synthetic binary");
    unsigned char output[EVP_MAX_MD_SIZE];
    unsigned int count{};
    if (!EVP_DigestFinal_ex(context.get(), output, &count))
        throw std::runtime_error("SHA-256 finalization failed");
    return hex(output, count);
}
void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
template<class Action>
void rejects(Action action) {
    try { action(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Expected integrity rejection");
}
struct Fixture {
    std::uint8_t secret[64]{}, pub[32]{};
    Fixture() { std::uint8_t seed[32]{42}; crypto_ed25519_key_pair(secret, pub, seed); }
    std::string signed_json(const Json& doc) const {
        const auto body = doc.dump();
        std::uint8_t signature[64];
        crypto_ed25519_sign(signature, secret, reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        return hex(signature, 64) + "\n" + body;
    }
};
}

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("Pass a disposable fixture directory");
        const std::filesystem::path root(argv[1]);
        std::filesystem::create_directories(root);
        Fixture signer;
        const auto key = hex(signer.pub, 32);
        const auto commit = std::string(40, 'a');
        std::unordered_map<std::string, std::string> bytes{
            {"aimval.exe", std::string(16 * 1024 * 1024, 'e')},
            {"aimval_quick_host.exe", std::string(4 * 1024 * 1024, 'q')},
            {"ENGINE.DLL", std::string(8 * 1024 * 1024, 'd')},
            {"data/maps.bin", std::string(32 * 1024 * 1024, 'a')}
        };
        const auto write = [&](const std::string& path) {
            const auto file = root / path;
            std::filesystem::create_directories(file.parent_path());
            std::ofstream stream(file, std::ios::binary);
            stream << bytes.at(path);
            if (!stream) throw std::runtime_error("Cannot write synthetic fixture");
        };
        for (const auto& [path, _] : bytes) write(path);
        Json files = Json::array();
        for (const auto& [path, value] : bytes)
            files.push_back({{"path", path}, {"size", value.size()}, {"sha256", hash(value)}});
        const auto signed_channels = signer.signed_json({{"live", "release-1"}, {"dev", "release-2"}});
        const auto signed_manifest = signer.signed_json({{"version", "release-1"},
            {"launcher", {{"path", "AimValLauncher.exe"}, {"size", 1u}, {"sha256", hash("l")}}},
            {"files", files}, {"content", {{"upstreamCommit", commit}, {"files", Json::array()}}},
            {"notes", "fixture"}});
        const auto manifest = verify_release_proof(signed_channels, signed_manifest, "live", "release-1", commit, key);
        require(signed_game_binary(manifest, "engine.dll"), "Windows path comparison must be case-insensitive");
        require(extra_runtime_file(manifest, "ENGINE.DLL") == ExtraRuntimeFile::none,
                "An expected signed DLL is checked by hash, not treated as an extra");
        require(extra_runtime_file(manifest, "unsigned.DLL") == ExtraRuntimeFile::warn_dll,
                "Unknown root DLL must warn, never claim a signed identity");
        auto managed_missing = manifest;
        std::erase_if(managed_missing.files, [](const File& file) { return file.path == "aimval_quick_host.exe"; });
        require(extra_runtime_file(managed_missing, "aimval_quick_host.exe") == ExtraRuntimeFile::reject_managed_executable,
                "Missing signed identity for a managed helper must still reject");
        require(unchanged_runtime_layout(true, {}, {}), "An unchanged clean layout may launch");
        require(!unchanged_runtime_layout(true, {}, {"ReShade.dll"}), "A new extra requires warning before launch");
        require(!unchanged_runtime_layout(true, {"ReShade.dll"}, {"ReShade.dll", "later.dll"}),
                "A changed extra DLL list invalidates earlier consent");
        require(!unchanged_runtime_layout(false, {}, {}), "An unreadable final layout cannot launch");
        require(unchanged_runtime_layout(true, {"ReShade.dll"}, {"ReShade.dll"}),
                "An unchanged warned layout may launch after consent");
        const auto warning = unverified_dll_warning({L"ReShade.dll"});
        require(warning.find(L"ReShade.dll") != std::wstring::npos && warning.find(L"not fully verified") != std::wstring::npos,
                "Extra DLL warning must name the DLL and not imply all files verified");
        require(root_loader_binary("unsigned.DLL") && !signed_game_binary(manifest, "unsigned.dll"),
                "Unsigned root DLL must not match a signed identity");
        require(root_loader_binary("aimval_quick_host.exe") && !root_loader_binary("unrelated.exe"),
                "Check the actual helper rather than unrelated local tools");
        int checks = 0;
        const auto match = [&](const File& file) {
            ++checks;
            const auto path = root / file.path;
            return std::filesystem::file_size(path) == file.size && hash_file(path) == file.hash;
        };
        const auto start = std::chrono::steady_clock::now();
        require(runtime_files_match(manifest, match), "Verified synthetic binaries");
        const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        require(checks == 3, "Must not hash arbitrary assets at Play");
        require(bytes.at("aimval.exe").size() == 16u * 1024u * 1024u, "Fixture size");
        bytes["aimval.exe"].back() ^= 1;
        write("aimval.exe");
        require(!runtime_files_match(manifest, match), "Reject same-size tampering");
        bytes["aimval.exe"].back() ^= 1;
        write("aimval.exe");
        require(runtime_files_match(manifest, match), "Verified repair should restore launch readiness");
        bytes["ENGINE.DLL"].back() ^= 1;
        write("ENGINE.DLL");
        require(!runtime_files_match(manifest, match), "DLLs must be verified, not only game EXE");
        bytes["ENGINE.DLL"].back() ^= 1;
        rejects([&] { verify_release_proof(signed_channels, signed_manifest, "dev", "release-1", commit, key); });
        rejects([&] { verify_release_proof(signed_channels, signed_manifest, "live", "unsigned", commit, key); });
        rejects([&] { verify_release_proof(signed_channels, signed_manifest, "live", "release-1", std::string(40, 'b'), key); });
        auto tampered_manifest = signed_manifest;
        tampered_manifest[0] = tampered_manifest[0] == '0' ? '1' : '0';
        rejects([&] { verify_release_proof(signed_channels, tampered_manifest, "live", "release-1", commit, key); });
        auto tampered_channels = signed_channels;
        tampered_channels[0] = tampered_channels[0] == '0' ? '1' : '0';
        rejects([&] { verify_release_proof(tampered_channels, signed_manifest, "live", "release-1", commit, key); });
        rejects([&] { verify_release_proof({}, signed_manifest, "live", "release-1", commit, key); });
        std::cout << "Signed proof/identity, same-size EXE and DLL corruption, repair, channel binding, unsigned layout and asset-skip checks passed.\n"
                  << "Synthetic warm Linux file SHA-256: 28 MiB across 3 binaries in " << ms << " ms; not a Windows disk or launch benchmark.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
