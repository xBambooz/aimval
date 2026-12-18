#pragma once

#include "shader_library.hpp"

#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace av {

class ShaderBlob {
public:
    ShaderBlob() = default;
    ShaderBlob(const void* data, std::size_t size) noexcept : data_(data), size_(size) {}
    explicit ShaderBlob(Microsoft::WRL::ComPtr<ID3DBlob> owned) noexcept
        : data_(owned ? owned->GetBufferPointer() : nullptr),
          size_(owned ? owned->GetBufferSize() : 0),
          owned_(std::move(owned)) {}

    const void* GetBufferPointer() const noexcept { return data_; }
    std::size_t GetBufferSize() const noexcept { return size_; }
    explicit operator bool() const noexcept { return data_ != nullptr && size_ > 0; }

    const ShaderBlob* operator->() const noexcept { return this; }

private:
    const void* data_{};
    std::size_t size_{};
    Microsoft::WRL::ComPtr<ID3DBlob> owned_;
};

// Loads precompiled DXBC from the build-time versioned ShaderLibrary.
// Retains optional dev hot-reload when AIMVAL_SHADER_HOT_RELOAD=1.
class ShaderBytecode {
public:
    ShaderBytecode(std::string_view source, const char* name)
        : source_(source), name_(name) {}

    static ShaderBytecode from_library(const char* pass)
    {
        return ShaderBytecode(pass);
    }

    ShaderBlob get(const char* entry, const char* profile, const char* defines = "")
    {
        if (pass_ != nullptr) {
            const auto& precompiled = ShaderLibrary::embedded().require(pass_, entry, profile, defines);
            if (hot_reload_enabled()) {
                if (auto reloaded = try_hot_reload(entry, profile, precompiled)) {
                    return reloaded;
                }
            }
            return ShaderBlob(precompiled.data, precompiled.size);
        }

        const std::pair<std::string, std::string> key{entry, profile};
        std::lock_guard lock(mutex_);
        if (const auto found = blobs_.find(key); found != blobs_.end()) {
            return ShaderBlob(found->second);
        }

        Microsoft::WRL::ComPtr<ID3DBlob> code, error;
        if (FAILED(D3DCompile(source_.data(), source_.size(), name_, nullptr, nullptr,
                              entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &error))) {
            throw std::runtime_error(error ? static_cast<const char*>(error->GetBufferPointer())
                                           : std::string("Could not compile shader ") + name_);
        }
        blobs_.emplace(key, code);
        return ShaderBlob(code);
    }

private:
    explicit ShaderBytecode(const char* pass) : name_(pass), pass_(pass) {}

    static bool hot_reload_enabled() noexcept
    {
        char* val = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&val, &len, "AIMVAL_SHADER_HOT_RELOAD") != 0 || !val) {
            return false;
        }
        const bool on = std::strcmp(val, "1") == 0;
        std::free(val);
        return on;
    }

    class DevInclude final : public ID3DInclude {
    public:
#ifdef AV_RENDER_SHADER_DIR
        static std::filesystem::path source(const std::filesystem::path& file)
        {
#ifdef AV_RENDER_PRIVATE_SHADER_DIR
            const auto overlay = std::filesystem::path(AV_RENDER_PRIVATE_SHADER_DIR) / file;
            if (std::filesystem::is_regular_file(overlay)) return overlay;
#endif
            return std::filesystem::path(AV_RENDER_SHADER_DIR) / file;
        }
        HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID,
                               LPCVOID* data, UINT* bytes) override
        {
            std::ifstream in(source(name), std::ios::binary | std::ios::ate);
            if (!in) return E_FAIL;
            const auto sz = in.tellg();
            std::vector<char> buf(static_cast<std::size_t>(sz));
            in.seekg(0, std::ios::beg);
            if (!buf.empty() && !in.read(buf.data(), sz)) return E_FAIL;
            auto* mem = new char[buf.size()];
            if (!buf.empty()) std::memcpy(mem, buf.data(), buf.size());
            *data = mem;
            *bytes = static_cast<UINT>(buf.size());
            return S_OK;
        }
        HRESULT __stdcall Close(LPCVOID data) override
        {
            delete[] static_cast<const char*>(data);
            return S_OK;
        }
#endif
    };

    ShaderBlob try_hot_reload(const char* entry, const char* profile, const ShaderBlobView& precompiled)
    {
#ifdef AV_RENDER_SHADER_DIR
        const auto src = DevInclude::source(std::string(pass_) + ".hlsl");
        std::error_code ec;
        if (!std::filesystem::exists(src, ec)) {
            return {};
        }
        DevInclude inc;
        Microsoft::WRL::ComPtr<ID3DBlob> code, error;
        const std::wstring wsrc = src.wstring();
        const HRESULT hr = D3DCompileFromFile(wsrc.c_str(), nullptr, &inc, entry, profile,
                                              precompiled.compile_flags, 0, &code, &error);
        if (FAILED(hr) || !code) {
            throw std::runtime_error(
                "Hot-reload shader compile failed for " + std::string(pass_) + ":" + entry +
                (error ? std::string("\n") + static_cast<const char*>(error->GetBufferPointer())
                       : ""));
        }
        return ShaderBlob(std::move(code));
#else
        (void)entry;
        (void)profile;
        (void)precompiled;
        return {};
#endif
    }

    std::string_view source_;
    const char* name_{};
    const char* pass_{};
    std::mutex mutex_;
    std::map<std::pair<std::string, std::string>, Microsoft::WRL::ComPtr<ID3DBlob>> blobs_;
};

} // namespace av
