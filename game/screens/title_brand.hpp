#pragma once

#include "av/ui/rml_context.hpp"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StringUtilities.h>

#include <string_view>
#include <utility>

namespace aimval {

inline void apply_title_brand(const av::RmlContext& ui, Rml::Element* brand, std::string_view version)
{
    if (!brand) return;
    if (ui.has_asset("ui/brand/aimval-logo.svg") && ui.has_asset("ui/brand/aimval-text-logo-white.svg")) {
        brand->SetInnerRML("<svg id='brand-logo' src='/ui/brand/aimval-logo.svg' aria-hidden='true'/>"
                           "<svg id='brand-wordmark' src='/ui/brand/aimval-text-logo-white.svg' aria-hidden='true'/>");
    }
    if (!version.empty()) {
        auto label = brand->GetOwnerDocument()->CreateElement("span");
        label->SetClass("brand-version", true);
        label->SetInnerRML(Rml::StringUtilities::EncodeRml(Rml::String(version)));
        brand->AppendChild(std::move(label));
        brand->SetClass("has-build-version", true);
        if (brand->HasAttribute("aria-label")) brand->SetAttribute("aria-label", "AimVal " + Rml::String(version));
    }
}

}
