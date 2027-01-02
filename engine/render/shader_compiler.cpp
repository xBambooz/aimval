#include "shader_library.hpp"

#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <nlohmann/json.hpp>
#include <wrl/client.h>
#ifndef _WIN32
#include <vkd3d_shader.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using nlohmann::json;

namespace {

std::string read_text_file(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw std::runtime_error("Could not read file: " + path.string());
    }
    const auto sz = in.tellg();
    std::string data(static_cast<std::size_t>(sz), '\0');
    in.seekg(0, std::ios::beg);
    if (!data.empty() && !in.read(data.data(), sz)) {
        throw std::runtime_error("Failed reading file: " + path.string());
    }
    return data;
}

fs::path shader_file(const fs::path& first, const fs::path& fallback, const fs::path& name)
{
    const auto candidate = first / name;
    return fs::is_regular_file(candidate) ? candidate : fallback / name;
}

class IncludeTracker final : public ID3DInclude {
public:
    IncludeTracker(fs::path root_dir, fs::path fallback)
        : root_dir_(std::move(root_dir)), fallback_(std::move(fallback)) {}

    HRESULT __stdcall Open(D3D_INCLUDE_TYPE /*IncludeType*/, LPCSTR pFileName,
                           LPCVOID /*pParentData*/, LPCVOID* ppData, UINT* pBytes) override
    {
        fs::path candidate = shader_file(root_dir_, fallback_, pFileName);
        std::error_code ec;
        if (!fs::exists(candidate, ec)) {
            return E_FAIL;
        }
        candidate = fs::weakly_canonical(candidate, ec);
        std::string content;
        try {
            content = read_text_file(candidate);
        } catch (...) {
            return E_FAIL;
        }
        included_files_.insert(candidate);
        source_hash_ = av::fnv1a_64(content, source_hash_);
        auto* buf = new char[content.size()];
        std::memcpy(buf, content.data(), content.size());
        *ppData = buf;
        *pBytes = static_cast<UINT>(content.size());
        return S_OK;
    }

    HRESULT __stdcall Close(LPCVOID pData) override
    {
        delete[] static_cast<const char*>(pData);
        return S_OK;
    }

    const std::set<fs::path>& included_files() const noexcept { return included_files_; }
    std::uint64_t source_hash() const noexcept { return source_hash_; }

private:
    fs::path root_dir_;
    fs::path fallback_;
    std::set<fs::path> included_files_;
    std::uint64_t source_hash_{14695981039346656037ull};
};

struct ReflectionInfo {
    std::uint32_t cbuffer_mask{};
    std::uint32_t srv_mask{};
    std::uint32_t sampler_mask{};
    std::uint64_t binding_hash{};
    struct Binding {
        D3D_SHADER_INPUT_TYPE type{};
        std::string name;
        UINT slot{};
        UINT count{};
    };
    struct InputParam {
        std::string semantic;
        UINT index{};
    };
    std::vector<Binding> bindings;
    std::vector<InputParam> inputs;
};

void add_binding(ReflectionInfo& info, ReflectionInfo::Binding binding)
{
    if (binding.slot < 32) {
        const std::uint32_t bit = 1u << binding.slot;
        if (binding.type == D3D_SIT_CBUFFER || binding.type == D3D_SIT_TBUFFER) {
            info.cbuffer_mask |= bit;
        } else if (binding.type == D3D_SIT_TEXTURE || binding.type == D3D_SIT_STRUCTURED ||
                   binding.type == D3D_SIT_BYTEADDRESS) {
            info.srv_mask |= bit;
        } else if (binding.type == D3D_SIT_SAMPLER) {
            info.sampler_mask |= bit;
        }
    }
    info.bindings.push_back(std::move(binding));
}

#ifdef _WIN32
void read_dxbc(ReflectionInfo& info, const void* data, std::size_t size)
{
    ComPtr<ID3D11ShaderReflection> refl;
    const HRESULT hr = D3DReflect(data, size, IID_PPV_ARGS(&refl));
    if (FAILED(hr) || !refl) {
        throw std::runtime_error("D3DReflect failed with HRESULT " + std::to_string(hr));
    }

    D3D11_SHADER_DESC desc{};
    if (FAILED(refl->GetDesc(&desc))) {
        throw std::runtime_error("ID3D11ShaderReflection::GetDesc failed");
    }

    for (UINT i = 0; i < desc.BoundResources; ++i) {
        D3D11_SHADER_INPUT_BIND_DESC b{};
        if (FAILED(refl->GetResourceBindingDesc(i, &b))) {
            throw std::runtime_error("GetResourceBindingDesc failed");
        }
        add_binding(info, {b.Type, b.Name ? b.Name : "", b.BindPoint, b.BindCount});
    }

    for (UINT i = 0; i < desc.InputParameters; ++i) {
        D3D11_SIGNATURE_PARAMETER_DESC p{};
        if (FAILED(refl->GetInputParameterDesc(i, &p))) {
            throw std::runtime_error("GetInputParameterDesc failed");
        }
        info.inputs.push_back({p.SemanticName ? p.SemanticName : "", p.SemanticIndex});
    }
}
#else
// Names and slots come from the RDEF chunk: a header of eight words, then eight words per binding.
void read_resources(ReflectionInfo& info, const char* data, std::size_t size)
{
    const auto word = [&](std::size_t offset) {
        std::uint32_t value{};
        if (offset > size || size - offset < sizeof(value)) throw std::runtime_error("Truncated RDEF chunk");
        std::memcpy(&value, data + offset, sizeof(value));
        return value;
    };
    const std::size_t count = word(8);
    const std::size_t first = word(12);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = first + i * 32;
        const std::size_t name = word(at);
        if (name >= size) throw std::runtime_error("Bad resource name in RDEF chunk");
        add_binding(info, {static_cast<D3D_SHADER_INPUT_TYPE>(word(at + 4)),
                           std::string(data + name, strnlen(data + name, size - name)),
                           word(at + 20), word(at + 24)});
    }
}

void read_dxbc(ReflectionInfo& info, const void* data, std::size_t size)
{
    const vkd3d_shader_code code{data, size};
    vkd3d_shader_dxbc_desc dxbc{};
    if (vkd3d_shader_parse_dxbc(&code, 0, &dxbc, nullptr) < 0) {
        throw std::runtime_error("Could not parse compiled shader");
    }
    for (std::size_t i = 0; i < dxbc.section_count; ++i) {
        const auto& section = dxbc.sections[i];
        if (std::memcmp(&section.tag, "RDEF", 4) == 0) {
            read_resources(info, static_cast<const char*>(section.data.code), section.data.size);
        }
    }
    vkd3d_shader_free_dxbc(&dxbc);

    vkd3d_shader_signature inputs{};
    if (vkd3d_shader_parse_input_signature(&code, &inputs, nullptr) < 0) {
        throw std::runtime_error("Could not read shader inputs");
    }
    for (unsigned i = 0; i < inputs.element_count; ++i) {
        info.inputs.push_back({inputs.elements[i].semantic_name, inputs.elements[i].semantic_index});
    }
    vkd3d_shader_free_shader_signature(&inputs);
}
#endif

ReflectionInfo reflect_dxbc(const void* data, std::size_t size)
{
    ReflectionInfo info{};
    read_dxbc(info, data, size);
    std::uint64_t h = 14695981039346656037ull;

    std::sort(info.bindings.begin(), info.bindings.end(),
              [](const auto& a, const auto& b) {
                  if (a.type != b.type) return a.type < b.type;
                  if (a.slot != b.slot) return a.slot < b.slot;
                  return a.name < b.name;
              });
    for (const auto& b : info.bindings) {
        h = av::fnv1a_64(std::to_string(static_cast<int>(b.type)), h);
        h = av::fnv1a_64(":", h);
        h = av::fnv1a_64(b.name, h);
        h = av::fnv1a_64("@", h);
        h = av::fnv1a_64(std::to_string(b.slot), h);
        h = av::fnv1a_64(";", h);
    }

    for (const auto& input : info.inputs) {
        h = av::fnv1a_64(input.semantic, h);
        h = av::fnv1a_64("#", h);
        h = av::fnv1a_64(std::to_string(input.index), h);
        h = av::fnv1a_64(";", h);
    }

    info.binding_hash = h;
    return info;
}

std::string format_semantic(std::string_view sem, UINT idx)
{
    if (sem == "SV_VertexID" || sem == "SV_InstanceID" || sem == "SV_Position" || sem == "SV_POSITION") {
        return std::string(sem);
    }
    if (idx == 0 && (sem == "POSITION" || sem == "NORMAL" || sem == "TANGENT" ||
                     sem == "COLOR" || sem == "BLENDINDICES" || sem == "BLENDWEIGHT")) {
        return std::string(sem);
    }
    return std::string(sem) + std::to_string(idx);
}

void validate_expected_bindings(const json& expected, const ReflectionInfo& refl,
                                std::string_view pass, std::string_view entry)
{
    if (expected.is_null()) return;

    if (expected.contains("inputs")) {
        std::vector<std::string> actual_inputs;
        for (const auto& inp : refl.inputs) {
            actual_inputs.push_back(format_semantic(inp.semantic, inp.index));
        }
        for (const auto& req : expected.at("inputs")) {
            const std::string want = req.get<std::string>();
            if (std::find(actual_inputs.begin(), actual_inputs.end(), want) == actual_inputs.end()) {
                throw std::runtime_error("Binding parity failure in " + std::string(pass) + ":" +
                                         std::string(entry) + " - missing input semantic '" + want + "'");
            }
        }
    }

    const auto check_resource_list = [&](const char* key, auto pred, const char* kind_label) {
        if (!expected.contains(key)) return;
        for (const auto& item : expected.at(key)) {
            const std::string name = item.at("name").get<std::string>();
            const UINT slot = item.at("slot").get<UINT>();
            const bool found = std::any_of(refl.bindings.begin(), refl.bindings.end(),
                                           [&](const ReflectionInfo::Binding& b) {
                                               return pred(b.type) && b.name == name && b.slot == slot;
                                           });
            if (!found) {
                throw std::runtime_error("Binding parity failure in " + std::string(pass) + ":" +
                                         std::string(entry) + " - missing " + kind_label + " '" +
                                         name + "' at slot " + std::to_string(slot));
            }
        }
    };

    check_resource_list("cbuffers",
                        [](D3D_SHADER_INPUT_TYPE t) { return t == D3D_SIT_CBUFFER || t == D3D_SIT_TBUFFER; },
                        "cbuffer");
    check_resource_list("srvs",
                        [](D3D_SHADER_INPUT_TYPE t) {
                            return t == D3D_SIT_TEXTURE || t == D3D_SIT_STRUCTURED ||
                                   t == D3D_SIT_BYTEADDRESS;
                        },
                        "SRV");
    check_resource_list("samplers",
                        [](D3D_SHADER_INPUT_TYPE t) { return t == D3D_SIT_SAMPLER; },
                        "sampler");
}

UINT parse_compile_flags(const json& flags_arr)
{
    UINT flags = 0;
    for (const auto& f : flags_arr) {
        const std::string s = f.get<std::string>();
        if (s == "O3") {
            flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
        } else if (s == "STRICTNESS") {
            flags |= D3DCOMPILE_ENABLE_STRICTNESS;
        } else if (s == "WX") {
            flags |= D3DCOMPILE_WARNINGS_ARE_ERRORS;
        } else {
            throw std::runtime_error("Unknown shader compiler flag in manifest: " + s);
        }
    }
    return flags;
}

std::string depfile_escape(const fs::path& p)
{
    std::string s = p.generic_string();
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == ' ') {
            out += "\\ ";
        } else {
            out += c;
        }
    }
    return out;
}

int run_build(const fs::path& manifest_path, const fs::path& out_bin,
              const fs::path& out_cpp, const fs::path& depfile_path, const fs::path& fallback_dir)
{
    const std::string manifest_text = read_text_file(manifest_path);
    const json manifest = json::parse(manifest_text);
    const std::uint32_t library_version = manifest.at("library_version").get<std::uint32_t>();
    const fs::path shader_dir = fs::weakly_canonical(manifest_path).parent_path();

    std::set<fs::path> all_deps;
    all_deps.insert(fs::weakly_canonical(manifest_path));

    struct CompiledEntry {
        std::string pass;
        std::string entry;
        std::string profile;
        std::string defines;
        std::uint64_t source_hash{};
        std::uint32_t compile_flags{};
        ReflectionInfo refl;
        std::vector<std::uint8_t> dxbc;
    };

    std::vector<CompiledEntry> compiled;
    std::uint64_t combined_flags_hash = 14695981039346656037ull;

    for (const auto& pass_obj : manifest.at("passes")) {
        const std::string pass = pass_obj.at("pass").get<std::string>();
        const std::string rel_src = pass_obj.at("source").get<std::string>();
        const fs::path src_path = fs::weakly_canonical(shader_file(shader_dir, fallback_dir, rel_src));
        all_deps.insert(src_path);

        const std::string src_text = read_text_file(src_path);
        const std::uint64_t base_src_hash = av::fnv1a_64(src_text);
        const UINT base_flags = pass_obj.contains("flags") ? parse_compile_flags(pass_obj.at("flags")) : 0;

        for (const auto& shader_obj : pass_obj.at("shaders")) {
            const std::string entry = shader_obj.at("entry").get<std::string>();
            const std::string profile = shader_obj.at("profile").get<std::string>();
            const UINT flags = shader_obj.contains("flags")
                                   ? parse_compile_flags(shader_obj.at("flags"))
                                   : base_flags;
            combined_flags_hash = av::fnv1a_64(std::to_string(flags), combined_flags_hash);

            std::vector<std::pair<std::string, std::string>> defs;
            if (shader_obj.contains("defines")) {
                for (const auto& d : shader_obj.at("defines")) {
                    defs.emplace_back(d.at("name").get<std::string>(),
                                      d.value("value", std::string("1")));
                }
                std::sort(defs.begin(), defs.end());
            }

            std::string defines_str;
            std::vector<D3D_SHADER_MACRO> macros;
            macros.reserve(defs.size() + 1);
            for (const auto& [k, v] : defs) {
                if (!defines_str.empty()) defines_str += ';';
                defines_str += k + "=" + v;
                macros.push_back({k.c_str(), v.c_str()});
            }
            macros.push_back({nullptr, nullptr});

            IncludeTracker includes(shader_dir, fallback_dir);
            ComPtr<ID3DBlob> code;
            ComPtr<ID3DBlob> errors;
            const std::wstring wsrc = src_path.wstring();
            const HRESULT hr = D3DCompileFromFile(
                wsrc.c_str(),
                defs.empty() ? nullptr : macros.data(),
                &includes,
                entry.c_str(),
                profile.c_str(),
                flags,
                0,
                &code,
                &errors);

            if (FAILED(hr) || !code) {
                std::string msg = "Shader compile failed for " + pass + ":" + entry +
                                  " (" + profile + ")";
                if (!defines_str.empty()) msg += " [" + defines_str + "]";
                if (errors && errors->GetBufferPointer()) {
                    msg += "\n" + std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                              errors->GetBufferSize());
                }
                throw std::runtime_error(msg);
            }

            for (const auto& inc : includes.included_files()) {
                all_deps.insert(inc);
            }

            ReflectionInfo refl = reflect_dxbc(code->GetBufferPointer(), code->GetBufferSize());
            if (shader_obj.contains("expected_bindings")) {
                validate_expected_bindings(shader_obj.at("expected_bindings"), refl, pass, entry);
            }

            CompiledEntry item{};
            item.pass = pass;
            item.entry = entry;
            item.profile = profile;
            item.defines = defines_str;
            item.source_hash = base_src_hash ^ includes.source_hash();
            item.compile_flags = flags;
            item.refl = std::move(refl);
            const auto* ptr = static_cast<const std::uint8_t*>(code->GetBufferPointer());
            item.dxbc.assign(ptr, ptr + code->GetBufferSize());
            compiled.push_back(std::move(item));
        }
    }

    // Build string table and entry table.
    std::string string_table;
    auto intern = [&](std::string_view s) -> std::uint32_t {
        const std::uint32_t off = static_cast<std::uint32_t>(string_table.size());
        string_table.append(s);
        string_table.push_back('\0');
        return off;
    };

    std::vector<av::ShaderLibEntry> records;
    records.reserve(compiled.size());
    for (const auto& c : compiled) {
        av::ShaderLibEntry rec{};
        rec.key_hash = av::shader_key_hash(c.pass, c.entry, c.profile, c.defines);
        rec.pass_offset = intern(c.pass);
        rec.entry_offset = intern(c.entry);
        rec.profile_offset = intern(c.profile);
        rec.defines_offset = intern(c.defines);
        rec.source_hash = c.source_hash;
        rec.compile_flags = c.compile_flags;
        rec.cbuffer_mask = c.refl.cbuffer_mask;
        rec.srv_mask = c.refl.srv_mask;
        rec.sampler_mask = c.refl.sampler_mask;
        rec.binding_hash = c.refl.binding_hash;
        rec.dxbc_size = static_cast<std::uint32_t>(c.dxbc.size());
        records.push_back(rec);
    }

    const std::size_t header_and_entries =
        sizeof(av::ShaderLibHeader) + records.size() * sizeof(av::ShaderLibEntry);
    const std::size_t blob_start = (header_and_entries + string_table.size() + 3u) & ~std::size_t(3u);

    std::size_t cursor = blob_start;
    for (std::size_t i = 0; i < compiled.size(); ++i) {
        records[i].dxbc_offset = static_cast<std::uint32_t>(cursor);
        cursor = (cursor + compiled[i].dxbc.size() + 3u) & ~std::size_t(3u);
    }

    av::ShaderLibHeader header{};
    std::memcpy(header.magic, "AVSH", 4);
    header.format_version = av::kShaderLibFormatVersion;
    header.library_version = library_version;
    header.entry_count = static_cast<std::uint32_t>(records.size());
    header.string_table_size = static_cast<std::uint32_t>(string_table.size());
    header.compiler_flags_hash = combined_flags_hash;
    header.manifest_hash = av::fnv1a_64(manifest_text);

    std::vector<std::uint8_t> binary(cursor, 0);
    std::memcpy(binary.data(), &header, sizeof(header));
    std::memcpy(binary.data() + sizeof(header), records.data(),
                records.size() * sizeof(av::ShaderLibEntry));
    std::memcpy(binary.data() + header_and_entries, string_table.data(), string_table.size());
    for (std::size_t i = 0; i < compiled.size(); ++i) {
        std::memcpy(binary.data() + records[i].dxbc_offset,
                    compiled[i].dxbc.data(), compiled[i].dxbc.size());
    }

    // Sanity-check the serialized binary using ShaderLibrary::from_memory.
    const auto roundtrip = av::ShaderLibrary::from_memory(binary);
    if (roundtrip.entry_count() != compiled.size()) {
        throw std::runtime_error("Serialized shader library entry count mismatch");
    }

    if (out_bin.has_parent_path()) fs::create_directories(out_bin.parent_path());
    {
        std::ofstream out(out_bin, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("Failed to open output binary: " + out_bin.string());
        out.write(reinterpret_cast<const char*>(binary.data()),
                  static_cast<std::streamsize>(binary.size()));
    }

    if (out_cpp.has_parent_path()) fs::create_directories(out_cpp.parent_path());
    {
        std::ofstream cpp(out_cpp, std::ios::binary | std::ios::trunc);
        if (!cpp) throw std::runtime_error("Failed to open output cpp: " + out_cpp.string());
        cpp << "#include \"shader_library.hpp\"\n\n"
            << "namespace av {\n"
            << "namespace {\n"
            << "alignas(4) constexpr std::uint8_t kEmbeddedShaderLibrary[] = {\n";
        for (std::size_t i = 0; i < binary.size(); ++i) {
            if (i % 16 == 0) cpp << "    ";
            cpp << static_cast<unsigned>(binary[i]) << ',';
            if (i % 16 == 15 || i + 1 == binary.size()) cpp << '\n';
        }
        cpp << "};\n"
            << "} // namespace\n\n"
            << "std::span<const std::uint8_t> embedded_shader_library_bytes() noexcept\n"
            << "{\n"
            << "    return kEmbeddedShaderLibrary;\n"
            << "}\n"
            << "} // namespace av\n";
    }

    if (!depfile_path.empty()) {
        if (depfile_path.has_parent_path()) fs::create_directories(depfile_path.parent_path());
        std::ofstream dep(depfile_path, std::ios::binary | std::ios::trunc);
        if (!dep) throw std::runtime_error("Failed to open depfile: " + depfile_path.string());
        dep << depfile_escape(out_bin) << " " << depfile_escape(out_cpp) << ":";
        for (const auto& d : all_deps) {
            dep << " \\\n  " << depfile_escape(d);
        }
        dep << "\n";
    }

    std::cout << "Compiled " << compiled.size() << " DXBC shaders into " << out_bin.string()
              << " (" << binary.size() << " bytes, version " << library_version << ")\n";
    return 0;
}

template <typename Fn>
void expect_throws(Fn&& fn, const char* label)
{
    bool threw = false;
    try {
        fn();
    } catch (const std::exception&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error(std::string("Expected exception was not thrown: ") + label);
    }
}

int run_verify(const fs::path& bin_path, const fs::path& manifest_path)
{
    const auto lib = av::ShaderLibrary::from_file(bin_path);
    if (lib.entry_count() == 0) {
        throw std::runtime_error("Shader library has 0 entries");
    }

    for (const auto& entry : lib.entries()) {
        const auto refl = reflect_dxbc(entry.data, entry.size);
        if (refl.binding_hash != entry.binding_hash ||
            refl.cbuffer_mask != entry.cbuffer_mask ||
            refl.srv_mask != entry.srv_mask ||
            refl.sampler_mask != entry.sampler_mask) {
            throw std::runtime_error("Reflection binding parity mismatch in AVSH for " +
                                     std::string(entry.pass) + ":" + std::string(entry.entry));
        }
    }

    if (!manifest_path.empty()) {
        const json manifest = json::parse(read_text_file(manifest_path));
        const std::uint32_t expected_ver = manifest.at("library_version").get<std::uint32_t>();
        if (lib.library_version() != expected_ver) {
            throw std::runtime_error("Library version mismatch against manifest");
        }
        std::size_t expected_count = 0;
        for (const auto& pass_obj : manifest.at("passes")) {
            const std::string pass = pass_obj.at("pass").get<std::string>();
            for (const auto& shader_obj : pass_obj.at("shaders")) {
                ++expected_count;
                const std::string entry = shader_obj.at("entry").get<std::string>();
                const std::string profile = shader_obj.at("profile").get<std::string>();
                std::vector<std::pair<std::string, std::string>> defs;
                if (shader_obj.contains("defines")) {
                    for (const auto& d : shader_obj.at("defines")) {
                        defs.emplace_back(d.at("name").get<std::string>(),
                                          d.value("value", std::string("1")));
                    }
                    std::sort(defs.begin(), defs.end());
                }
                std::string defines_str;
                for (const auto& [k, v] : defs) {
                    if (!defines_str.empty()) defines_str += ';';
                    defines_str += k + "=" + v;
                }
                const auto& blob = lib.require(pass, entry, profile, defines_str);
                if (shader_obj.contains("expected_bindings")) {
                    const auto refl = reflect_dxbc(blob.data, blob.size);
                    validate_expected_bindings(shader_obj.at("expected_bindings"), refl, pass, entry);
                }
            }
        }
        if (lib.entry_count() != expected_count) {
            throw std::runtime_error("Entry count mismatch against manifest");
        }
    }

    // Negative validation checks on AVSH parser.
    expect_throws([&] {
        std::array<std::uint8_t, 8> tiny{};
        (void)av::ShaderLibrary::from_memory(tiny);
    }, "truncated header");

    std::ifstream raw(bin_path, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(raw)),
                                    std::istreambuf_iterator<char>());
    expect_throws([&] {
        auto bad = bytes;
        bad[0] = 'X';
        (void)av::ShaderLibrary::from_memory(bad);
    }, "invalid magic");

    expect_throws([&] {
        auto bad = bytes;
        const std::uint32_t bad_ver = 999;
        std::memcpy(bad.data() + 4, &bad_ver, sizeof(bad_ver));
        (void)av::ShaderLibrary::from_memory(bad);
    }, "unsupported format version");

    expect_throws([&] {
        auto bad = bytes;
        const std::uint32_t zero_ver = 0;
        std::memcpy(bad.data() + 8, &zero_ver, sizeof(zero_ver));
        (void)av::ShaderLibrary::from_memory(bad);
    }, "zero library version");

    expect_throws([&] {
        (void)lib.require("nonexistent_pass", "missing_entry", "vs_5_0");
    }, "missing shader key");

    if (lib.find("nonexistent_pass", "missing_entry", "vs_5_0") != nullptr) {
        throw std::runtime_error("find() should return nullptr for missing shader");
    }

    std::cout << "Verified " << lib.entry_count() << " DXBC shaders in " << bin_path.string()
              << " (version " << lib.library_version() << ", binding parity OK, negative checks OK)\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        fs::path manifest_path;
        fs::path out_bin;
        fs::path out_cpp;
        fs::path depfile_path;
        fs::path verify_bin;
        fs::path fallback_dir;

        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error("Missing value for " + std::string(arg));
                return argv[++i];
            };
            if (arg == "--manifest") manifest_path = next();
            else if (arg == "--shader-dir") fallback_dir = next();
            else if (arg == "--out-bin") out_bin = next();
            else if (arg == "--out-cpp") out_cpp = next();
            else if (arg == "--depfile") depfile_path = next();
            else if (arg == "--verify") verify_bin = next();
            else throw std::runtime_error("Unknown argument: " + std::string(arg));
        }

        if (!verify_bin.empty()) {
            return run_verify(verify_bin, manifest_path);
        }
        if (manifest_path.empty() || out_bin.empty() || out_cpp.empty()) {
            throw std::runtime_error(
                "Usage: av_shader_compiler --manifest <path> --out-bin <avsh> --out-cpp <cpp>"
                " [--depfile <d>] [--shader-dir <fallback>]");
        }
        return run_build(manifest_path, out_bin, out_cpp, depfile_path, fallback_dir);
    } catch (const std::exception& e) {
        std::cerr << "av_shader_compiler error: " << e.what() << "\n";
        return 1;
    }
}
