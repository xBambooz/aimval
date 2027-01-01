#pragma once

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <map>
#include <mutex>
#include <string>


namespace av::client {

// Bytecode is device-independent. Serialize only requests for the same compiler inputs.
inline HRESULT compile_shader_once(const char* source, std::size_t size, const char* label, const char* entry,
                                   const char* profile, UINT flags, ID3DBlob** code, ID3DBlob** errors)
{
    struct Cached {
        std::mutex mutex;
        Microsoft::WRL::ComPtr<ID3DBlob> bytecode;
    };
    static std::mutex mutex;
    static std::map<std::string, Cached> shaders;
    std::string key = std::to_string(flags);
    key.append(1, '\0').append(entry).append(1, '\0').append(profile).append(1, '\0');
    // Keep a null label distinct from an empty one, including for debug bytecode.
    key.append(1, label ? '1' : '0');
    if (label) key.append(label).append(1, '\0');
    key.append(source, size);
    Cached* kept;
    {
        std::lock_guard lock(mutex);
        kept = &shaders.try_emplace(key).first->second;
    }

    std::lock_guard lock(kept->mutex);
    if (kept->bytecode) return kept->bytecode.CopyTo(code);
    const HRESULT result = D3DCompile(source, size, label, nullptr, nullptr, entry, profile, flags, 0, code, errors);
    if (SUCCEEDED(result)) {
        kept->bytecode = *code;
    }
    return result;
}

}
