// VALORANT settings import wizard.
// port: app/valorant-import-ui.js:13-175 and app/valorant-import.css @ e2f5531
#include "player_screens.hpp"

#include "valorant_import.hpp"
#include "welcome_news.hpp"
#include "updates.hpp"

#include "av/core/file_layers.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>

namespace aimval {
namespace {

std::vector<std::filesystem::path> pick_valorant_files(HWND window, std::wstring title,
                                                      std::wstring filter)
{
    std::array<wchar_t, 32768> files{};
    const auto directory = valorant_config_root();
    OPENFILENAMEW picker{};
    picker.lStructSize = sizeof(picker);
    picker.hwndOwner = window;
    constexpr wchar_t patterns[] = L"\0*.ini;*.json\0";
    filter.append(patterns, std::size(patterns) - 1);
    picker.lpstrFilter = filter.c_str();
    picker.lpstrFile = files.data();
    picker.nMaxFile = static_cast<DWORD>(files.size());
    picker.lpstrInitialDir = directory.c_str();
    picker.lpstrTitle = title.c_str();
    picker.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
        OFN_ALLOWMULTISELECT | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&picker)) {
        if (CommDlgExtendedError()) {
            throw std::runtime_error("Could not open the settings picker.");
        }
        return {};
    }
    const std::filesystem::path first(files.data());
    const wchar_t* next = files.data() + wcslen(files.data()) + 1;
    if (!*next) {
        return {first};
    }
    std::vector<std::filesystem::path> result;
    while (*next) {
        result.push_back(first / next);
        next += wcslen(next) + 1;
    }
    return result;
}

std::wstring lower_name(const std::filesystem::path& file)
{
    auto name = file.filename().wstring();
    CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
    return name;
}

}

void PlayerScreens::open_import_wizard()
{
    if (import_.document) {
        return;
    }
    import_ = {};
    open_import_panel();
    update_import_wizard();
}

void PlayerScreens::open_import_panel()
{
    import_.document = ui_.context().LoadDocument("ui/screens/valorant_import.rml");
    if (!import_.document) {
        throw std::runtime_error("Could not load the settings import screen");
    }
    // The import panel is its own document, so it carries the motion classes itself.
    import_.document->SetClass("es-ui-performance",
                               menus_.settings_.interface_mode == InterfaceMode::performance);
    import_.document->SetClass("es-ui-reduced-motion", ui_reduced_motion());
    for (const char* event : {"click", "change"}) {
        import_.document->AddEventListener(event, this);
    }
    import_.document->AddEventListener("keydown", this, true);
    import_.document->Show(Rml::ModalFlag::Modal, Rml::FocusFlag::Document);
    import_.document->GetElementById("vi-close")->Focus();
}

void PlayerScreens::open_welcome(bool startup, bool new_player)
{
    if (import_.document) return;
    const auto news = load_welcome_news(data_ / "welcome-news.json");
    const auto version = running_build_version(av::executable_folder());
    auto& settings = menus_.settings_;
    const auto display = welcome_display(startup, new_player && !settings.welcome_seen,
                                         version, settings.welcome_news_version, news);
    if (display == WelcomeDisplay::none) return;

    import_ = {};
    if (!version.empty() && news.version == version) {
        import_.steps.push_back(WelcomeStep::news);
        import_.news_version = version;
        import_.news = news.items;
        import_.news_images = news.images;
    }
    if (display == WelcomeDisplay::guide) {
        import_.steps.insert(import_.steps.end(), {WelcomeStep::online,
                                                   WelcomeStep::tips, WelcomeStep::settings});
    }
    open_import_panel();
    update_import_wizard();
    if (startup) {
        settings.welcome_seen = true;
        if (!import_.news_version.empty()) settings.welcome_news_version = import_.news_version;
        menus_.save();
    }
}

void PlayerScreens::capture_welcome(StartupImport mode)
{
    if (import_.document) return;
    import_ = {};
    const auto news = load_welcome_news(data_ / "welcome-news.json");
    import_.news_version = news.version;
    import_.news = news.items;
    import_.news_images = news.images;
    import_.steps = {WelcomeStep::news, WelcomeStep::online,
                     WelcomeStep::tips, WelcomeStep::settings};
    switch (mode) {
    case StartupImport::welcome_online: import_.step = 1; break;
    case StartupImport::welcome_tips: import_.step = 2; break;
    case StartupImport::welcome_import: import_.step = 3; break;
    default: break;
    }
    open_import_panel();
    update_import_wizard();
}

void PlayerScreens::update_welcome()
{
    auto* document = import_.document;
    const auto step = import_.steps[import_.step];
    const bool last = import_.step + 1 == import_.steps.size();
    const auto button = [&](std::string_view action, std::string_view label,
                            std::string_view style = "es-control") {
        return std::format("<button action='{}' class='{}'>{}</button>", action, style,
                           t(label));
    };
    const auto paragraph = [&](std::string_view text) { return "<p>" + t(text) + "</p>"; };
    std::string footer;
    if (!last) footer += button("vi-close", "Skip", "es-control welcome-skip");
    if (import_.step > 0) footer += button("welcome-back", "Back");
    footer += button("welcome-next", last ? "Done" : "Next",
                     step == WelcomeStep::settings ? "es-control" : "es-primary");
    auto* footer_element = document->GetElementById("vi-footer");
    set_text_if_changed(*footer_element, footer);
    footer_element->SetClass("hidden", false);
    if (const int focus = std::exchange(import_.focus_next, 0)) {
        auto* next = footer_element->QuerySelector("[action='welcome-next']");
        if (!next) next = footer_element->QuerySelector("[action='welcome-back']");
        if (next) next->Focus(focus == 2);
    }
    auto* panel = document->GetElementById("vi-panel");
    panel->SetClass("welcome-panel", true);
    panel->SetClass("welcome-single", import_.steps.size() == 1);
    std::string steps;
    for (std::size_t i = 0; i < import_.steps.size(); ++i) {
        const auto [label, icon] = [&]() -> std::pair<std::string_view, std::string_view> {
            switch (import_.steps[i]) {
            case WelcomeStep::news: return {"What's new in AIMVAL", "newspaper"};
            case WelcomeStep::online: return {"Play online", "globe"};
            case WelcomeStep::tips: return {"Get ready to play", "crosshair"};
            case WelcomeStep::settings: break;
            }
            return {"Import VALORANT settings", "download"};
        }();
        steps += std::format("<button action='welcome-step' index='{}' icon='{}' class='welcome-step'>{}</button>",
                             i, icon, t(label));
    }
    auto* rail = document->GetElementById("vi-steps");
    set_text_if_changed(*rail, steps);
    for (int i = 0; i < rail->GetNumChildren(); ++i) {
        const bool current = std::size_t(i) == import_.step;
        rail->GetChild(i)->SetClass("on", current);
        rail->GetChild(i)->SetAttribute("aria-current", current ? "step" : "false");
    }
    document->GetElementById("vi-close")->SetAttribute("aria-label", tr("Close"));
    if (step == WelcomeStep::settings) return;

    std::string title;
    std::string body = std::format("<div class='welcome-content {} {}'>", std::exchange(import_.enter, {}),
                                   "");
    switch (step) {
    case WelcomeStep::news:
        title = tr("What's new in AIMVAL") + " " + import_.news_version;
        if (!import_.news_images.empty() && std::ranges::all_of(import_.news_images, [&](const auto& image) {
                return ui_.has_asset(image);
            })) {
            body += "<div class='welcome-art es-raised'>";
            for (const auto& image : import_.news_images)
                body += std::format("<div><img src='/{}' aria-hidden='true'/></div>", markup(image));
            body += "</div>";
        }
        body += "<ul class='welcome-news'>";
        for (const auto& note : import_.news) body += "<li>" + t(note) + "</li>";
        body += "</ul>";
        break;
    case WelcomeStep::online: {
        title = tr("Play online");
        body += "<div class='welcome-row'>" +
            paragraph("Open Servers, choose a room with space and select Join. Sign in from your profile if asked.") +
            button("welcome-servers", "Open Servers") + "</div>";
        body += "<div class='welcome-photos'>";
        for (const auto& [id, label] : std::array{
                std::pair{"servers", "Server browser"},
                std::pair{"duels", "Duels"},
                std::pair{"deathmatch", "Deathmatch"}}) {
            const auto asset = std::format("ui/menu/welcome/{}.jpg", id);
            if (ui_.has_asset(asset)) {
                body += std::format("<div class='{}'><img src='/{}'/><p>{}</p></div>",
                                    std::string_view(id) == "servers" ? "welcome-browser" : "",
                                    asset, t(label));
            }
        }
        body += "</div>";
        break;
    }
    case WelcomeStep::tips: {
        title = tr("Get ready to play");
        body += "<section><h3>" + t("Training and settings") + "</h3><div class='welcome-list'>";
        body += paragraph("Choose a drill in Practice and select Start training.");
        body += paragraph("Set Sensitivity under Settings, General, or tune it in Calibration.");
        body += paragraph("In Settings, open Crosshair, paste your code and select Import code.");
        body += "</div></section><section><h3>" + t("During a match") + "</h3><div class='welcome-list'>";
        const auto bindings = [&](const char* action) {
            std::string keys;
            const auto& binds = menus_.settings_.binds;
            const auto found = binds.find(action);
            if (found != binds.end() && found->is_array()) {
                for (const auto& key : *found) {
                    if (!key.is_number_unsigned() && !key.is_number_integer()) continue;
                    const auto value = key.get<int>();
                    if (value <= 0) continue;
                    if (!keys.empty()) keys += " / ";
                    keys += tr(format_keybind_code(static_cast<unsigned>(value)));
                }
            }
            return keys.empty() ? tr("Unbound") : keys;
        };
        for (const auto& [label, action] : std::array{
                std::pair{"Buy menu", "buyMenu"}, std::pair{"Global chat", "allChat"},
                std::pair{"Scoreboard", "scoreboard"}}) {
            body += std::format("<div class='welcome-bind'><span>{}</span><strong>{}</strong></div>",
                                t(label), markup(bindings(action)));
        }
        body += "</div></section>";
        break;
    }
    case WelcomeStep::settings: break;
    }
    set_text(document, "vi-title", markup(title));
    set_text_if_changed(*document->GetElementById("vi-body"), body + "</div>");
    add_button_icons(*document);
}

void PlayerScreens::close_import_wizard()
{
    if (!import_.document) {
        return;
    }
    DragAcceptFiles(static_cast<HWND>(menus_.window_), FALSE);
    import_.document->Close();
    import_ = {};
    pending_scroll_ = -1.0f;
    update_ = true;
}

void PlayerScreens::add_import_files(const std::vector<std::filesystem::path>& files)
{
    if (!import_.document || files.empty()) {
        return;
    }
    import_.status.clear();
    import_.preview.reset();
    try {
        auto combined = import_.files;
        for (const auto& file : files) {
            const auto same = [&](const auto& other) { return lower_name(other) == lower_name(file); };
            if (std::ranges::count_if(files, same) > 1) {
                throw std::runtime_error(
                    "Choose only one copy of each file, from the same account.");
            }
            std::erase_if(combined, same);
            combined.push_back(file);
        }
        import_.preview = preview_valorant_import(combined);
        import_.files = std::move(combined);
        import_.help_open = false;
        if (import_.preview->diffs.empty() && import_.preview->imported.profiles.empty()) {
            import_.status = "No supported settings found in these files.";
        }
    } catch (const std::exception& error) {
        import_.status = tr("Could not read settings: ") + tr(error.what());
    }
    update_import_wizard();
}

void PlayerScreens::update_import_wizard()
{
    auto* document = import_.document;
    if (!document) {
        return;
    }
    const bool welcome = !import_.steps.empty();
    const bool settings = !welcome || import_.steps[import_.step] == WelcomeStep::settings;
    DragAcceptFiles(static_cast<HWND>(menus_.window_), settings ? TRUE : FALSE);
    if (welcome) {
        update_welcome();
        if (!settings) return;
    }
    const auto focus = ui_.context().GetFocusElement();
    const auto focus_action = focus && focus->GetOwnerDocument() == document
        ? focus->GetAttribute<Rml::String>("action", "") : Rml::String{};
    const int focus_index = focus && !focus_action.empty() ? focus->GetAttribute<int>("index", -1) : -1;
    const bool focus_profile = focus && focus->GetId() == "vi-profile";
    float scroll = 0.0f;
    if (auto* body = document->GetElementById("vi-body")) scroll = body->GetScrollTop();
    set_text(document, "vi-title", t("Import VALORANT settings"));
    const auto button = [&](std::string_view action, std::string_view label,
                            std::string_view style, bool enabled = true) {
        return std::format("<button action='{}' class='{}' {}>{}</button>", action, style,
                           enabled ? "" : "disabled", t(label));
    };
    const auto disclosure = [&](std::string_view action, const std::string& label, bool open) {
        return std::format(
            "<button action='{}' class='vi-summary es-quiet' aria-expanded='{}'>"
            "<span class='inline vi-marker es-red'>{}</span>{}</button>",
            action, open ? "true" : "false", open ? "-" : "+", label);
    };

    std::string body = std::format("<div class='{}'>", std::exchange(import_.enter, {}));
    body += disclosure("vi-help", t("Where to find your settings"), import_.help_open);
    if (import_.help_open) {
        body += std::format(
            "<div class='vi-help'>"
            "<p>1. {}</p>"
            "<p>2. {} <span class='inline es-red-2'>%LOCALAPPDATA%\\VALORANT\\Saved\\Config</span></p>"
            "<p>3. {}</p><p>4. {}</p><p>5. {}</p><p class='es-muted'>{}</p></div>",
            t("Close VALORANT so its latest settings are saved."),
            t("In File Explorer, paste this folder in the address bar:"),
            t("Open the account folder you used last. Windows holds RiotUserSettings.ini."),
            t("WindowsClient holds GameUserSettings.ini and BackupKeybinds.json."),
            t("Add files from different folders in turn, from one account only."),
            t("Files stay on this computer. VALORANT files are never changed."));
    }
    body += std::format("<button action='vi-choose' class='vi-drop es-line-2'>{}</button>",
                        t("Drop settings files here, or click to choose"));
    body += "<div class='vi-actions'>" +
        button("vi-choose", "Add files...", welcome && import_.preview ? "es-control" : "es-primary") +
        button("vi-detect", "Detect VALORANT config", "es-control") +
        button("vi-clear", "Clear selected files", "es-control", !import_.files.empty()) +
        button("vi-undo", "Undo last import", "es-control", has_import_backup(menus_.path_)) +
        "</div>";
    if (import_.accounts.size() > 1) {
        body += std::format("<div class='vi-accounts'><span class='es-muted'>{}</span>",
                            t("Detected accounts"));
        for (std::size_t i = 0; i < import_.accounts.size(); ++i) {
            const auto& id = import_.accounts[i].account_id;
            body += std::format(
                "<button action='vi-account' index='{}' class='es-control'>{}</button>", i,
                markup(id.substr(0, std::min<std::size_t>(12, id.size()))));
        }
        body += "</div>";
    }

    if (import_.preview) {
        const auto& preview = *import_.preview;
        std::string names;
        for (const auto& file : preview.files) {
            names += (names.empty() ? "" : ", ") + file.filename().string();
        }
        body += std::format("<div class='vi-review'><h3>{}</h3><p class='es-muted'>{}</p>", t("Review import"),
                            markup(names));
        if (!preview.imported.profiles.empty()) {
            body += std::format(
                "<div class='vi-profile'><span class='es-muted'>{}</span>"
                "<select id='vi-profile' class='es-control'>",
                t("Crosshair profile"));
            for (std::size_t i = 0; i < preview.imported.profiles.size(); ++i) {
                const auto& profile = preview.imported.profiles[i];
                body += std::format("<option value='{}' {}>{}{}</option>", i,
                                    i == preview.profile ? "selected" : "", markup(profile.name),
                                    profile.active ? " " + t("(active in VALORANT)") : "");
            }
            body += "</select></div>";
        }
        if (!preview.diffs.empty()) {
            body += "<div class='vi-changes'>";
            for (const auto& diff : preview.diffs) {
                body += std::format("<div class='vi-change'><span>{}</span><strong>{}</strong></div>",
                                    t(diff.label), markup(diff.after));
            }
            body += "</div>";
        }
        body += disclosure("vi-details",
                           std::format("{} ({} {})", t("Skipped settings and limitations"),
                                       preview.imported.unhandled, t("other saved entries")),
                           import_.details_open);
        if (import_.details_open) {
            body += "<div class='vi-help'>";
            for (const auto& warning : preview.imported.warnings) {
                body += "<p>" + t(warning) + "</p>";
            }
            body += "</div>";
        }
        body += button("vi-apply", "Apply", "es-primary vi-apply",
                       !preview.diffs.empty() || !preview.imported.profiles.empty());
        body += "</div>";
    }
    if (!import_.status.empty()) {
        body += std::format("<p class='es-red-2 vi-note{}'>{}</p>",
                            import_.status == import_.status_shown ? "" : " vi-ask",
                            t(import_.status));
    }
    body += "</div>";
    import_.status_shown = import_.status;
    auto* body_content = document->GetElementById("vi-body");
    set_text_if_changed(*body_content, body);
    add_button_icons(*document);
    if (focus_profile) {
        if (auto* profile = document->GetElementById("vi-profile")) profile->Focus();
    } else if (!focus_action.empty()) {
        const auto selector = focus_index < 0 ? std::format("[action='{}']", focus_action)
            : std::format("[action='{}'][index='{}']", focus_action, focus_index);
        if (auto* control = body_content->QuerySelector(selector)) {
            if (!control->HasAttribute("disabled")) control->Focus();
        }
    }
    if (auto* body_element = document->GetElementById("vi-body")) {
        body_element->SetScrollTop(scroll);
        pending_scroll_ = scroll;
    }
}

void PlayerScreens::handle_import_event(Rml::Event& event)
{
    auto* element = event.GetTargetElement();
    if (event.GetId() == Rml::EventId::Keydown) {
        const auto key = event.GetParameter("key_identifier", 0);
        if (element && element->GetTagName() == "button" && !element->HasAttribute("disabled") &&
            (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER || key == Rml::Input::KI_SPACE)) {
            event.StopImmediatePropagation();
            element->Click();
        }
        return;
    }
    if (event.GetId() == Rml::EventId::Change) {
        auto* select = dynamic_cast<Rml::ElementFormControlSelect*>(element);
        if (!select || select->GetId() != "vi-profile" || !import_.preview) {
            return;
        }
        const int index = std::atoi(select->GetValue().c_str());
        if (index >= 0 && std::size_t(index) < import_.preview->imported.profiles.size() &&
            std::size_t(index) != import_.preview->profile) {
            try {
                import_.preview =
                    preview_valorant_import(import_.files, true, index);
            } catch (const std::exception& error) {
                import_.preview.reset();
                import_.status = tr("Could not read settings: ") + tr(error.what());
            }
            // The select cannot be rebuilt while it dispatches its own change.
            import_.dirty = true;
        }
        return;
    }
    while (element && element->GetAttribute<Rml::String>("action", {}).empty()) {
        element = element->GetParentNode();
    }
    if (!element || element->HasAttribute("disabled")) {
        return;
    }
    const auto action = element->GetAttribute<Rml::String>("action", {});
    const int index = element->GetAttribute<int>("index", -1);
    if (action == "vi-close") {
        import_.closing = true;
        return;
    }
    if (action.starts_with("welcome-")) {
        if (action == "welcome-servers") {
            menus_.account_.page = DuelAccount::Page::servers;
            menus_.duel_lobby_action("servers");
            import_.closing = menus_.screen_ == Screen::servers;
            return;
        }
        import_.enter = "from-right";
        if (action == "welcome-step" && index >= 0 && std::size_t(index) < import_.steps.size()) {
            if (std::size_t(index) == import_.step) {
                import_.enter = {};
                return;
            }
            if (std::size_t(index) <= import_.step) import_.enter = "from-left";
            import_.step = std::size_t(index);
        } else if (action == "welcome-back") {
            import_.enter = "from-left";
            if (import_.step > 0) --import_.step;
        } else if (action == "welcome-next") {
            if (import_.step + 1 >= import_.steps.size()) {
                import_.closing = true;
                return;
            }
            ++import_.step;
        }
        import_.status.clear();
        import_.dirty = true;
        import_.document->GetElementById("vi-body")->SetScrollTop(0);
        pending_scroll_ = -1.0f;
        if (action != "welcome-step") import_.focus_next = element->IsPseudoClassSet("focus-visible") ? 2 : 1;
        return;
    }
    auto& settings = menus_.settings_;
    if (action == "vi-help") {
        import_.help_open = !import_.help_open;
    } else if (action == "vi-details") {
        import_.details_open = !import_.details_open;
    } else if (action == "vi-clear") {
        import_.files.clear();
        import_.accounts.clear();
        import_.preview.reset();
        import_.status.clear();
    } else {
        import_.status.clear();
        try {
            if (action == "vi-choose") {
                add_import_files(pick_valorant_files(static_cast<HWND>(menus_.window_),
                    std::filesystem::u8path(tr("Choose VALORANT settings from one account")).wstring(),
                    std::filesystem::u8path(tr("VALORANT settings")).wstring()));
            } else if (action == "vi-detect") {
                import_.accounts = discover_valorant_accounts(valorant_config_root(), true);
                if (import_.accounts.empty()) {
                    import_.status = "No VALORANT config files found.";
                } else {
                    import_.files.clear();
                    add_import_files(import_.accounts.front().files);
                }
            } else if (action == "vi-account" && index >= 0 &&
                       std::size_t(index) < import_.accounts.size()) {
                import_.files.clear();
                add_import_files(import_.accounts[index].files);
            } else if (action == "vi-apply" && import_.preview) {
                auto next = import_.preview->imported.apply(settings, import_.preview->profile);
                enforce_competitive_lighting(next);
                apply_valorant_import(menus_.path_, settings, next);
                settings = std::move(next);
                finish_import();
                import_.status = "Settings imported.";
            } else if (action == "vi-undo") {
                settings = undo_valorant_import(menus_.path_, menus_.default_settings_);
                enforce_competitive_lighting(settings);
                menus_.save();
                finish_import();
                import_.status = "Previous settings restored.";
            }
        } catch (const std::exception& error) {
            import_.status = error.what();
        }
    }
    import_.dirty = true;
}

void PlayerScreens::finish_import()
{
    import_.files.clear();
    import_.preview.reset();
    update_ = true;
    import_.closing = import_.steps.empty();
}

}
