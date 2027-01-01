// VALORANT settings import wizard.
// port: app/valorant-import-ui.js:13-175 and app/valorant-import.css @ e2f5531
#include "player_screens.hpp"

#include "valorant_import.hpp"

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

std::vector<std::filesystem::path> pick_valorant_files(HWND window)
{
    std::array<wchar_t, 32768> files{};
    const auto directory = valorant_config_root();
    OPENFILENAMEW picker{};
    picker.lStructSize = sizeof(picker);
    picker.hwndOwner = window;
    picker.lpstrFilter = L"VALORANT settings\0*.ini;*.json\0\0";
    picker.lpstrFile = files.data();
    picker.nMaxFile = static_cast<DWORD>(files.size());
    picker.lpstrInitialDir = directory.c_str();
    picker.lpstrTitle = L"Choose VALORANT settings from one account";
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
    import_.document->Show(Rml::ModalFlag::Modal, Rml::FocusFlag::Document);
    DragAcceptFiles(static_cast<HWND>(menus_.window_), TRUE);
    update_import_wizard();
}

void PlayerScreens::close_import_wizard()
{
    if (!import_.document) {
        return;
    }
    DragAcceptFiles(static_cast<HWND>(menus_.window_), FALSE);
    import_.document->Close();
    import_ = {};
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
        import_.status = std::string("Could not read settings: ") + error.what();
    }
    update_import_wizard();
}

void PlayerScreens::update_import_wizard()
{
    auto* document = import_.document;
    if (!document) {
        return;
    }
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

    std::string body = disclosure("vi-help", t("Where to find your settings"), import_.help_open);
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
    body += "<div class='vi-actions'>" + button("vi-choose", "Add files...", "es-primary") +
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
                                    markup(diff.label), markup(diff.after));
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
                body += "<p>" + markup(warning) + "</p>";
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
                            markup(import_.status));
    }
    import_.status_shown = import_.status;
    body += std::format(
        "<button action='vi-hide' class='vi-hide es-quiet' aria-pressed='{}'>"
        "<span class='vi-check'></span><span>{}</span></button>",
        menus_.ui_prefs_.hide_startup_import ? "true" : "false",
        t("Don't show this on startup again"));
    set_text(document, "vi-body", body);
    if (auto* body_element = document->GetElementById("vi-body")) {
        body_element->SetScrollTop(scroll);
        pending_scroll_ = scroll;
    }
}

void PlayerScreens::handle_import_event(Rml::Event& event)
{
    auto* element = event.GetTargetElement();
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
                import_.status = std::string("Could not read settings: ") + error.what();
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
    auto& settings = menus_.settings_;
    if (action == "vi-help") {
        import_.help_open = !import_.help_open;
    } else if (action == "vi-details") {
        import_.details_open = !import_.details_open;
    } else if (action == "vi-hide") {
        menus_.ui_prefs_.hide_startup_import = !menus_.ui_prefs_.hide_startup_import;
        save_ui_preferences(menus_.ui_prefs_path_, menus_.ui_prefs_);
    } else if (action == "vi-clear") {
        import_.files.clear();
        import_.accounts.clear();
        import_.preview.reset();
        import_.status.clear();
    } else {
        import_.status.clear();
        try {
            if (action == "vi-choose") {
                add_import_files(pick_valorant_files(static_cast<HWND>(menus_.window_)));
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
            } else if (action == "vi-undo") {
                settings = undo_valorant_import(menus_.path_, menus_.default_settings_);
                enforce_competitive_lighting(settings);
                menus_.save();
                finish_import();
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
    import_.closing = true;
}

}
