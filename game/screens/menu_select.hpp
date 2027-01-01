#pragma once

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>

#include <optional>

namespace aimval {

class MenuSelect {
public:
    void update(Rml::Element* focus)
    {
        auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(focus);
        if (select && !select->IsSelectBoxVisible()) select = nullptr;
        if (select == opened()) return;

        if (auto* previous = opened()) previous->SetClass("menu-select-open", false);
        if (auto* option = active_option()) option->SetClass("menu-option-active", false);
        active_.reset();
        open_.reset();
        if (select) {
            open_.emplace(select->GetObserverPtr());
            select->SetClass("menu-select-open", true);
            select->SetClass("menu-select-compact", select->GetNumOptions() >= 10);
        }
    }

    void position_shadow()
    {
        auto* select = opened();
        if (!select) return;
        Rml::Element* list = nullptr;
        Rml::Element* shadow = nullptr;
        for (int child = 0; child < select->GetNumChildren(true); ++child) {
            auto* element = select->GetChild(child);
            if (element->GetTagName() == "selectbox") list = element;
            if (element->GetTagName() == "menu-select-shadow") shadow = element;
        }
        if (!list) return;
        if (!shadow) {
            shadow = select->AppendChild(select->GetOwnerDocument()->CreateElement("menu-select-shadow"), false);
        }
        // RmlUi gives the popup an inline z-index of 1. Its opaque fill covers the shadow center.
        const auto size = list->GetBox().GetSize(Rml::BoxArea::Border);
        const auto position = list->GetAbsoluteOffset(Rml::BoxArea::Border) -
                              select->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto shadow_size = size + Rml::Vector2f{80.f, 80.f};
        const auto shadow_offset = position - Rml::Vector2f{40.f, 22.f};
        if (shadow->GetBox().GetSize() != shadow_size) shadow->SetBox(Rml::Box(shadow_size));
        if (shadow->GetRelativeOffset(Rml::BoxArea::Border) != shadow_offset) {
            shadow->SetOffset(shadow_offset, select, true);
        }
    }

    bool dismiss(Rml::Element* focus)
    {
        update(focus);
        auto* select = static_cast<Rml::ElementFormControlSelect*>(opened());
        if (!select) return false;
        select->CancelSelectBox();
        update(focus);
        return true;
    }

    bool keydown(Rml::Element* focus, Rml::Input::KeyIdentifier key)
    {
        auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(focus);
        if (!select || select->IsDisabled()) return false;
        const bool enter = key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER;
        if (key == Rml::Input::KI_ESCAPE) return dismiss(select);
        if (enter && !select->IsSelectBoxVisible()) {
            select->ShowSelectBox();
            update(select);
            return true;
        }
        if (!select->IsSelectBoxVisible()) return false;
        update(select);
        if (enter) {
            if (auto* option = active_option()) option->Click();
            else select->HideSelectBox();
            update(opened());
            return true;
        }
        if (key != Rml::Input::KI_UP && key != Rml::Input::KI_DOWN) return false;

        const int step = key == Rml::Input::KI_UP ? -1 : 1;
        int index = select->GetSelection();
        auto* active = active_option();
        for (int i = 0; active && i < select->GetNumOptions(); ++i) {
            if (select->GetOption(i) == active) {
                index = i;
                break;
            }
        }
        for (int i = index + step; i >= 0 && i < select->GetNumOptions(); i += step) {
            auto* option = select->GetOption(i);
            if (option->HasAttribute("disabled")) continue;
            if (active) active->SetClass("menu-option-active", false);
            option->SetClass("menu-option-active", true);
            active_.emplace(option->GetObserverPtr());
            option->ScrollIntoView({Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest,
                                    Rml::ScrollBehavior::Instant, Rml::ScrollParentage::Closest});
            break;
        }
        return true;
    }

private:
    Rml::Element* opened() const { return open_ ? open_->get() : nullptr; }
    Rml::Element* active_option() const { return active_ ? active_->get() : nullptr; }

    std::optional<Rml::ObserverPtr<Rml::Element>> open_;
    std::optional<Rml::ObserverPtr<Rml::Element>> active_;
};

} // namespace aimval
