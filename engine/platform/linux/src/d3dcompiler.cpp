#include <d3dcompiler.h>
#include <vkd3d_shader.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// vkd3d-utils exports D3DCompile with the Windows calling convention, which DXVK Native does
// not use. The plain C API underneath works with both.
namespace {

class Blob final : public ID3DBlob {
public:
    Blob(const void* data, std::size_t size)
        : data_(static_cast<const char*>(data), static_cast<const char*>(data) + size) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    void* STDMETHODCALLTYPE GetBufferPointer() override { return data_.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return data_.size(); }

private:
    ~Blob() = default;
    std::vector<char> data_;
    std::atomic<ULONG> refs_{1};
};

int open_include(const char* name, bool local, const char* parent, void* context, vkd3d_shader_code* out)
{
    const void* data = nullptr;
    UINT size = 0;
    const auto type = local ? D3D_INCLUDE_LOCAL : D3D_INCLUDE_SYSTEM;
    if (FAILED(static_cast<ID3DInclude*>(context)->Open(type, name, parent, &data, &size)))
        return VKD3D_ERROR;
    *out = {data, size};
    return VKD3D_OK;
}

void close_include(const vkd3d_shader_code* code, void* context)
{
    static_cast<ID3DInclude*>(context)->Close(code->code);
}

}

HRESULT WINAPI D3DCompile(LPCVOID source, SIZE_T size, LPCSTR name, const D3D_SHADER_MACRO* defines,
                          ID3DInclude* include, LPCSTR entry, LPCSTR profile, UINT, UINT,
                          ID3DBlob** code, ID3DBlob** errors)
{
    if (code) *code = nullptr;
    if (errors) *errors = nullptr;

    std::vector<vkd3d_shader_macro> macros;
    for (; defines && defines->Name; ++defines) macros.push_back({defines->Name, defines->Definition});

    vkd3d_shader_preprocess_info preprocess{VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO};
    preprocess.macros = macros.data();
    preprocess.macro_count = static_cast<unsigned>(macros.size());
    if (include) {
        preprocess.pfn_open_include = open_include;
        preprocess.pfn_close_include = close_include;
        preprocess.include_context = include;
    }
    vkd3d_shader_hlsl_source_info hlsl{VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO, &preprocess};
    hlsl.entry_point = entry;
    hlsl.profile = profile;
    vkd3d_shader_compile_info info{VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, &hlsl};
    info.source = {source, size};
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.log_level = VKD3D_SHADER_LOG_ERROR;
    info.source_name = name;

    vkd3d_shader_code out{};
    char* messages = nullptr;
    const int result = vkd3d_shader_compile(&info, &out, &messages);
    if (errors && messages && *messages) *errors = new Blob(messages, std::strlen(messages) + 1);
    vkd3d_shader_free_messages(messages);
    if (result < 0) return E_FAIL;
    if (code) *code = new Blob(out.code, out.size);
    vkd3d_shader_free_shader_code(&out);
    return S_OK;
}

HRESULT WINAPI D3DCompileFromFile(LPCWSTR file, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                                  LPCSTR entry, LPCSTR profile, UINT flags, UINT effect_flags,
                                  ID3DBlob** code, ID3DBlob** errors)
{
    const std::filesystem::path path(file);
    std::ifstream in(path, std::ios::binary);
    if (!in) return E_FAIL;
    const std::string source{std::istreambuf_iterator<char>(in), {}};
    return D3DCompile(source.data(), source.size(), path.c_str(), defines, include, entry, profile,
                      flags, effect_flags, code, errors);
}
