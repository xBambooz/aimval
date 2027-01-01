#pragma once

#include "av/ui/rml_context.hpp"

#include <RmlUi/Core/Element.h>

namespace aimval {

inline void apply_title_brand(const av::RmlContext& ui, Rml::Element* brand)
{
    if (brand && ui.has_asset("ui/brand/aimval-logo.svg") &&
        ui.has_asset("ui/brand/aimval-text-logo-white.svg")) {
        brand->SetInnerRML(
            "<svg id='brand-logo' src='/ui/brand/aimval-logo.svg' aria-hidden='true'/>"
            "<svg id='brand-wordmark' src='/ui/brand/aimval-text-logo-white.svg' aria-hidden='true'/>");
    }
}

}
