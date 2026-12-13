#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace av {

inline constexpr std::uint32_t kShaderLibFormatVersion = 1;

struct ShaderLibHeader {
    char magic[4];
    std::uint32_t format_version;
    std::uint32_t library_version;
    std::uint32_t entry_count;
    std::uint32_t string_table_size;
    std::uint32_t reserved;
    std::uint64_t compiler_flags_hash;
    std::uint64_t manifest_hash;
};

static_assert(sizeof(ShaderLibHeader) == 40, "ShaderLibHeader layout must stay packed");

struct ShaderLibEntry {
    std::uint64_t key_hash;
    std::uint32_t pass_offset;
    std::uint32_t entry_offset;
    std::uint32_t profile_offset;
    std::uint32_t defines_offset;
    std::uint32_t dxbc_offset;
    std::uint32_t dxbc_size;
    std::uint64_t source_hash;
    std::uint32_t compile_flags;
    std::uint32_t cbuffer_mask;
    std::uint32_t srv_mask;
    std::uint32_t sampler_mask;
    std::uint64_t binding_hash;
};

static_assert(sizeof(ShaderLibEntry) == 64, "ShaderLibEntry layout must stay packed");

struct ShaderBlobView {
    const std::uint8_t* data{};
    std::size_t size{};
    std::string_view pass;
    std::string_view entry;
    std::string_view profile;
    std::string_view defines;
    std::uint64_t source_hash{};
    std::uint32_t compile_flags{};
    std::uint32_t cbuffer_mask{};
    std::uint32_t srv_mask{};
    std::uint32_t sampler_mask{};
    std::uint64_t binding_hash{};
};

inline std::uint64_t fnv1a_64(std::string_view bytes, std::uint64_t seed = 14695981039346656037ull) noexcept
{
    std::uint64_t h = seed;
    for (unsigned char c : bytes) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

inline std::uint64_t shader_key_hash(std::string_view pass, std::string_view entry,
                                     std::string_view profile, std::string_view defines = {}) noexcept
{
    std::uint64_t h = fnv1a_64(pass);
    h = fnv1a_64("|", h);
    h = fnv1a_64(entry, h);
    h = fnv1a_64("|", h);
    h = fnv1a_64(profile, h);
    h = fnv1a_64("|", h);
    h = fnv1a_64(defines, h);
    return h;
}

class ShaderLibrary {
public:
    static ShaderLibrary from_memory(std::span<const std::uint8_t> bytes);
    static ShaderLibrary from_file(const std::filesystem::path& path);
    static const ShaderLibrary& embedded();

    std::uint32_t library_version() const noexcept { return header_.library_version; }
    std::uint64_t compiler_flags_hash() const noexcept { return header_.compiler_flags_hash; }
    std::uint64_t manifest_hash() const noexcept { return header_.manifest_hash; }
    std::size_t entry_count() const noexcept { return entries_.size(); }

    const ShaderBlobView* find(std::string_view pass, std::string_view entry,
                               std::string_view profile, std::string_view defines = {}) const noexcept;
    const ShaderBlobView& require(std::string_view pass, std::string_view entry,
                                  std::string_view profile, std::string_view defines = {}) const;

    const std::vector<ShaderBlobView>& entries() const noexcept { return entries_; }

private:
    void parse(std::span<const std::uint8_t> bytes);

    std::vector<std::uint8_t> owned_storage_;
    ShaderLibHeader header_{};
    std::vector<ShaderBlobView> entries_;
    std::unordered_map<std::uint64_t, std::size_t> index_;
};

// Provided by the build-time generated shader library blob target.
std::span<const std::uint8_t> embedded_shader_library_bytes() noexcept;

} // namespace av
