#pragma once

#include <RmlUi/Core/ElementInstancer.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace av {

class RmlD3D11;

class MenuClips final : public Rml::ElementInstancer {
public:
    using Resolve = std::function<std::optional<std::filesystem::path>(std::string_view)>;
    MenuClips(RmlD3D11& renderer, Resolve resolve);
    ~MenuClips() override;
    void update(bool suspended);
    Rml::ElementPtr InstanceElement(Rml::Element*, const Rml::String&, const Rml::XMLAttributes&) override;
    void ReleaseElement(Rml::Element*) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
