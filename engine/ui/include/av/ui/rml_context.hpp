#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct ID3D11Device;
struct ID3D11DeviceContext;
namespace Rml { class Context; }

namespace av {

class RmlContext {
public:
    RmlContext(ID3D11Device*, ID3D11DeviceContext*, const std::filesystem::path& data_root);
    ~RmlContext();
    RmlContext(const RmlContext&) = delete;
    RmlContext& operator=(const RmlContext&) = delete;

    Rml::Context& context() const;
    void render(int width, int height, const std::function<void()>& before_draw = {});
    void suspend_clips();
    bool has_asset(std::string_view relative_path) const;
    // Rewrites .rcss and .svg files as they load. Also drops RmlUi's cached style sheets.
    void set_asset_filter(std::function<std::string(std::string_view name, std::string content)> filter);
    bool process_message(void* hwnd, unsigned msg, std::uintptr_t wp, std::intptr_t lp);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
