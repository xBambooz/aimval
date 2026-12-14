#include "shader_library.hpp"

#include <cstring>
#include <fstream>
#include <stdexcept>

namespace av {
namespace {

std::string_view read_cstr(std::span<const std::uint8_t> table, std::uint32_t offset)
{
    if (offset >= table.size()) {
        throw std::runtime_error("ShaderLibrary string offset out of bounds");
    }
    const char* begin = reinterpret_cast<const char*>(table.data() + offset);
    const std::size_t max_len = table.size() - offset;
    const void* nul = std::memchr(begin, '\0', max_len);
    if (!nul) {
        throw std::runtime_error("ShaderLibrary string entry is not null-terminated");
    }
    return std::string_view(begin, static_cast<const char*>(nul) - begin);
}

bool has_dxbc_magic(const std::uint8_t* data, std::size_t size) noexcept
{
    return size >= 32 && data[0] == 'D' && data[1] == 'X' && data[2] == 'B' && data[3] == 'C';
}

} // namespace

ShaderLibrary ShaderLibrary::from_memory(std::span<const std::uint8_t> bytes)
{
    ShaderLibrary lib;
    lib.parse(bytes);
    return lib;
}

ShaderLibrary ShaderLibrary::from_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw std::runtime_error("Could not open shader library: " + path.string());
    }
    const auto end = in.tellg();
    if (end < 0) {
        throw std::runtime_error("Could not determine shader library size: " + path.string());
    }
    std::vector<std::uint8_t> storage(static_cast<std::size_t>(end));
    in.seekg(0, std::ios::beg);
    if (!storage.empty() && !in.read(reinterpret_cast<char*>(storage.data()), end)) {
        throw std::runtime_error("Could not read shader library: " + path.string());
    }
    ShaderLibrary lib;
    lib.owned_storage_ = std::move(storage);
    lib.parse(lib.owned_storage_);
    return lib;
}

#ifndef AV_SHADER_COMPILER_TOOL
const ShaderLibrary& ShaderLibrary::embedded()
{
    static const ShaderLibrary instance = from_memory(embedded_shader_library_bytes());
    return instance;
}
#endif

void ShaderLibrary::parse(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() < sizeof(ShaderLibHeader)) {
        throw std::runtime_error("ShaderLibrary buffer is smaller than header");
    }
    std::memcpy(&header_, bytes.data(), sizeof(ShaderLibHeader));
    if (std::memcmp(header_.magic, "AVSH", 4) != 0) {
        throw std::runtime_error("ShaderLibrary invalid magic header");
    }
    if (header_.format_version != kShaderLibFormatVersion) {
        throw std::runtime_error("ShaderLibrary unsupported format version: " +
                                 std::to_string(header_.format_version));
    }
    if (header_.library_version == 0) {
        throw std::runtime_error("ShaderLibrary invalid library version 0");
    }

    const std::size_t entries_bytes = static_cast<std::size_t>(header_.entry_count) * sizeof(ShaderLibEntry);
    const std::size_t table_offset = sizeof(ShaderLibHeader) + entries_bytes;
    if (table_offset < sizeof(ShaderLibHeader) ||
        table_offset + header_.string_table_size < table_offset ||
        table_offset + header_.string_table_size > bytes.size()) {
        throw std::runtime_error("ShaderLibrary table exceeds buffer size");
    }

    const auto string_table = bytes.subspan(table_offset, header_.string_table_size);
    entries_.clear();
    entries_.reserve(header_.entry_count);
    index_.clear();
    index_.reserve(header_.entry_count);

    for (std::uint32_t i = 0; i < header_.entry_count; ++i) {
        ShaderLibEntry rec{};
        std::memcpy(&rec, bytes.data() + sizeof(ShaderLibHeader) + i * sizeof(ShaderLibEntry),
                    sizeof(ShaderLibEntry));
        if (rec.dxbc_offset < table_offset + header_.string_table_size ||
            static_cast<std::size_t>(rec.dxbc_offset) + rec.dxbc_size > bytes.size()) {
            throw std::runtime_error("ShaderLibrary entry DXBC range out of bounds");
        }
        const std::uint8_t* dxbc_ptr = bytes.data() + rec.dxbc_offset;
        if (!has_dxbc_magic(dxbc_ptr, rec.dxbc_size)) {
            throw std::runtime_error("ShaderLibrary entry lacks valid DXBC header");
        }

        ShaderBlobView view{};
        view.data = dxbc_ptr;
        view.size = rec.dxbc_size;
        view.pass = read_cstr(string_table, rec.pass_offset);
        view.entry = read_cstr(string_table, rec.entry_offset);
        view.profile = read_cstr(string_table, rec.profile_offset);
        view.defines = read_cstr(string_table, rec.defines_offset);
        view.source_hash = rec.source_hash;
        view.compile_flags = rec.compile_flags;
        view.cbuffer_mask = rec.cbuffer_mask;
        view.srv_mask = rec.srv_mask;
        view.sampler_mask = rec.sampler_mask;
        view.binding_hash = rec.binding_hash;

        const std::uint64_t expected_key = shader_key_hash(view.pass, view.entry, view.profile, view.defines);
        if (rec.key_hash != expected_key) {
            throw std::runtime_error("ShaderLibrary key hash mismatch for " + std::string(view.pass) +
                                     ":" + std::string(view.entry));
        }
        if (!index_.emplace(expected_key, entries_.size()).second) {
            throw std::runtime_error("ShaderLibrary duplicate entry for " + std::string(view.pass) +
                                     ":" + std::string(view.entry));
        }
        entries_.push_back(view);
    }
}

const ShaderBlobView* ShaderLibrary::find(std::string_view pass, std::string_view entry,
                                          std::string_view profile, std::string_view defines) const noexcept
{
    const auto key = shader_key_hash(pass, entry, profile, defines);
    const auto it = index_.find(key);
    if (it == index_.end()) {
        return nullptr;
    }
    const auto& candidate = entries_[it->second];
    if (candidate.pass != pass || candidate.entry != entry ||
        candidate.profile != profile || candidate.defines != defines) {
        return nullptr;
    }
    return &candidate;
}

const ShaderBlobView& ShaderLibrary::require(std::string_view pass, std::string_view entry,
                                             std::string_view profile, std::string_view defines) const
{
    const auto* found = find(pass, entry, profile, defines);
    if (!found) {
        throw std::runtime_error("Missing precompiled shader in AVSH library: pass=" +
                                 std::string(pass) + " entry=" + std::string(entry) +
                                 " profile=" + std::string(profile) +
                                 (defines.empty() ? "" : " defines=" + std::string(defines)));
    }
    return *found;
}

} // namespace av
