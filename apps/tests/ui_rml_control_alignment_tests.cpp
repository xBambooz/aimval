#include "av/ui/rml_context.hpp"
#include "av/core/log.hpp"
#include "lobby_motion.hpp"
#include "menu_select.hpp"
#include "menu_theme.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#include <d3d11.h>
#include <doctest/doctest.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr auto documents = "game/screens/documents";

fs::path stage_menu_data(const char* name)
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto staged = fs::path(AV_TEST_SCRATCH) / name / "data";
    fs::create_directories(staged / "ui" / "screens");
    constexpr auto copy = fs::copy_options::recursive | fs::copy_options::overwrite_existing;
    fs::copy(source / "data" / "ui", staged / "ui", copy);
    fs::copy(source / documents, staged / "ui" / "screens", copy);
    return staged;
}

bool is_control(const Rml::Element& element)
{
    const auto& tag = element.GetTagName();
    if (tag == "button" || tag == "select" || tag == "input" || tag == "tab") return true;
    std::istringstream classes(element.GetClassNames());
    for (std::string name; classes >> name;) {
        if (name.ends_with("-tab") || name.ends_with("-pill") || name.ends_with("-chip")) return true;
    }
    return false;
}

void collect_text(Rml::Element& element, std::vector<Rml::ElementText*>& labels)
{
    if (!element.IsVisible() || element.GetTagName() == "selectbox") return;
    if (auto* text = rmlui_dynamic_cast<Rml::ElementText*>(&element)) {
        if (text->GetText().find_first_not_of(" \t\r\n") != Rml::String::npos &&
            text->GetFontFaceHandle()) labels.push_back(text);
        return;
    }
    for (int i = 0; i < element.GetNumChildren(true); ++i) {
        collect_text(*element.GetChild(i), labels);
    }
}

std::optional<float> single_line_center(Rml::Element& element)
{
    std::vector<Rml::ElementText*> labels;
    collect_text(element, labels);
    std::optional<float> center;
    for (auto* text : labels) {
        const auto& font = Rml::GetFontEngineInterface()->GetFontMetrics(text->GetFontFaceHandle());
        float y = text->GetAbsoluteOffset().y;
        if (element.GetTagName() == "input") {
            // WidgetTextInput's text offset is the top of its first line.
            y += element.GetLineHeight() * 0.5f;
        } else {
            // InlineLevelBox_Text positions the text element at its first baseline.
            y -= (font.ascent - font.descent) * 0.5f;
            const float available = text->GetParentNode()->GetBox().GetSize().x;
            Rml::String line;
            int consumed = 0;
            float width = 0;
            if (available > 0 && !text->GenerateLine(line, consumed, width, 0, available, 0,
                                                     true, true, false)) return {};
        }
        if (center && std::abs(*center - y) > 1.0f) return {};
        center = y;
    }
    return center;
}

void check_controls(Rml::Element& element)
{
    if (!element.IsVisible()) return;
    const auto size = element.GetBox().GetSize();
    // The buy menu close mark intentionally follows its VALORANT HUD position.
    if (size.x > 0 && size.y > 0 && is_control(element) && !element.IsClassSet("buy-close")) {
        if (const auto center = single_line_center(element)) {
            const float control_center = element.GetAbsoluteOffset().y + size.y * 0.5f;
            const float offset = *center - control_center;
            INFO(element.GetTagName(), " #", element.GetId(), " .", element.GetClassNames(),
                 " [action=", element.GetAttribute<Rml::String>("action", {}), "] label offset ", offset, "px");
            CHECK(std::abs(offset) <= 1.0f);
        }
    }
    for (int i = 0; i < element.GetNumChildren(); ++i) check_controls(*element.GetChild(i));
}

void check_horizontal_center(Rml::ElementDocument& document, const char* selector)
{
    auto* button = document.QuerySelector(selector);
    REQUIRE(button);
    std::vector<Rml::ElementText*> labels;
    collect_text(*button, labels);
    REQUIRE(labels.size() == 1);
    Rml::String line;
    int consumed = 0;
    float width = 0;
    auto& label = *labels.front();
    const auto available = label.GetParentNode()->GetBox().GetSize().x;
    REQUIRE(label.GenerateLine(line, consumed, width, 0, available, 0, true, true, false));
    const auto text_center = label.GetAbsoluteOffset().x + width * 0.5f;
    const auto button_center = button->GetAbsoluteOffset(Rml::BoxArea::Border).x +
        button->GetBox().GetSize(Rml::BoxArea::Border).x * 0.5f;
    INFO(selector, " horizontal label offset ", text_center - button_center, "px");
    CHECK(std::abs(text_center - button_center) <= 1.0f);
}

void check_directory_baselines(Rml::ElementDocument& document)
{
    const auto baseline = [&document](const char* id) {
        auto* header = document.GetElementById(id);
        REQUIRE(header);
        std::vector<Rml::ElementText*> labels;
        collect_text(*header, labels);
        REQUIRE(labels.size() == 1);
        return labels.front()->GetAbsoluteOffset().y;
    };
    const float name = baseline("test-server-sort");
    CHECK(baseline("test-server-rules") == doctest::Approx(name));
    CHECK(baseline("test-server-time") == doctest::Approx(name));
}

void check_painted_control_heights(av::RmlContext& ui, ID3D11Device& device,
    ID3D11DeviceContext& gpu, ID3D11Texture2D& color, ID3D11RenderTargetView& target)
{
    constexpr UINT width = 1280, height = 720;
    constexpr D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sample;
    REQUIRE(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &sample)));
    ui.set_asset_filter([](std::string_view name, std::string content) {
        return aimval::themed_asset(name, std::move(content), aimval::themes.front());
    });
    auto& context = ui.context();
    auto* row = context.LoadDocument("ui/screens/online.rml");
    REQUIRE(row);
    auto* browse = row->QuerySelector("[action=servers]");
    REQUIRE(browse);
    browse->SetClass("es-control", false);
    browse->SetClass("es-quiet", true);
    row->GetElementById("room-rank-field")->SetClass("hidden", false);
    row->GetElementById("room-weapon-field")->SetClass("hidden", false);
    row->Show();
    constexpr float clear[]{0, 0, 0, 1};
    gpu.ClearRenderTargetView(&target, clear);
    ui.render(width, height);
    constexpr std::array selectors{"[action=join-room]", "[action=servers]", "#room-mode",
                                  "#room-code", "#room-rank", "#room-weapon"};
    std::array<Rml::Vector2i, selectors.size()> origins;
    for (std::size_t i = 0; i < origins.size(); ++i) {
        CAPTURE(std::string_view(selectors[i]));
        auto* control = row->QuerySelector(selectors[i]);
        REQUIRE(control);
        const auto pos = control->GetAbsoluteOffset(Rml::BoxArea::Border);
        origins[i] = {static_cast<int>(std::round(pos.x)) + 20, static_cast<int>(std::round(pos.y))};
        REQUIRE(origins[i].x >= 0);
        REQUIRE(origins[i].x < static_cast<int>(width));
        REQUIRE(origins[i].y > 0);
        REQUIRE(origins[i].y + 36 < static_cast<int>(height));
    }
    constexpr D3D11_BOX region{0, 0, 0, width, height, 1};
    gpu.CopySubresourceRegion(sample.Get(), 0, 0, 0, 0, &color, 0, &region);
    D3D11_MAPPED_SUBRESOURCE data{};
    REQUIRE(SUCCEEDED(gpu.Map(sample.Get(), 0, D3D11_MAP_READ, 0, &data)));
    std::array<int, selectors.size()> painted{};
    for (std::size_t i = 0; i < origins.size(); ++i) {
        const auto [x, y] = origins[i];
        const auto pixel = [&](int offset) {
            return static_cast<const unsigned char*>(data.pData) + (y + offset) * data.RowPitch + x * 4;
        };
        for (int offset = 0; offset <= 36; ++offset) {
            if (!std::equal(pixel(-1), pixel(-1) + 3, pixel(offset))) ++painted[i];
        }
    }
    gpu.Unmap(sample.Get(), 0);
    for (std::size_t i = 0; i < painted.size(); ++i) {
        CAPTURE(std::string_view(selectors[i]));
        CHECK(painted[i] == 36);
    }
    row->Close();
    context.Update();

    auto* home = context.LoadDocument("ui/screens/lobby.rml");
    REQUIRE(home);
    home->SetClass("home-active", true);
    home->SetClass("lab-drills", true);
    home->Show();
    auto step = home->CreateElement("button");
    step->SetId("test-drill-step");
    step->SetClass("ml-step-btn", true);
    step->SetAttribute("style", "position:absolute; left:20px; top:100px; width:36px; height:44px; "
                               "z-index:50; background-color:#10131a;");
    step->SetInnerRML("<span class='menu-chevron menu-chevron-left'></span>");
    home->AppendChild(std::move(step));
    gpu.ClearRenderTargetView(&target, clear);
    ui.render(width, height);
    gpu.CopySubresourceRegion(sample.Get(), 0, 0, 0, 0, &color, 0, &region);
    REQUIRE(SUCCEEDED(gpu.Map(sample.Get(), 0, D3D11_MAP_READ, 0, &data)));
    for (const auto* selector : {".home-arrow[step='-1']", ".home-arrow[step='1']", "#test-drill-step"}) {
        CAPTURE(std::string_view(selector));
        auto* button = home->QuerySelector(selector);
        REQUIRE(button);
        const auto position = button->GetAbsoluteOffset(Rml::BoxArea::Border);
        const auto box = button->GetBox().GetSize(Rml::BoxArea::Border);
        const int left = int(position.x + box.x / 2) - 7;
        const int top = int(position.y) + 4;
        const int bottom = int(position.y + box.y) - 4;
        REQUIRE(left >= 0);
        REQUIRE(left + 14 < int(width));
        REQUIRE(top >= 0);
        REQUIRE(bottom < int(height));
        int first = bottom, last = top;
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= left + 14; ++x) {
                const auto* rgb = static_cast<const unsigned char*>(data.pData) + y * data.RowPitch + x * 4;
                if (int(rgb[0]) + rgb[1] + rgb[2] < 450) continue;
                if (y < first) first = y;
                if (y > last) last = y;
            }
        }
        CHECK(first <= last);
        CHECK(std::abs((first + last + 1) / 2.f - (position.y + box.y / 2)) <= 0.5f);
    }
    gpu.Unmap(sample.Get(), 0);
    home->Close();
    context.Update();
}

} // namespace

TEST_CASE("RmlUi menu control text is vertically centered")
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto staged = stage_menu_data("control-alignment");
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &gpu)));
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    const D3D11_TEXTURE2D_DESC desc{2560, 1440, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                   D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &target)));
    gpu->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    av::RmlContext ui(device.Get(), gpu.Get(), staged);
    auto& context = ui.context();
    for (const auto& entry : fs::directory_iterator(source / documents)) {
        if (entry.path().extension() != ".rml") continue;
        const auto name = entry.path().filename().string();
        INFO(name);
        auto* document = context.LoadDocument("ui/screens/" + name);
        REQUIRE(document);
        document->Show();
        Rml::ElementList selects;
        document->QuerySelectorAll(selects, "select");
        for (auto* element : selects) {
            auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(element);
            if (select && select->GetNumOptions() == 0) {
                select->Add("Ascent", "ascent");
                select->SetSelection(0);
            }
        }
        if (name == "lobby.rml") {
            document->SetClass("lab-shell", true);
            document->SetClass("lab-drills", true);
            document->GetElementById("ml-title-row")->SetInnerRML(
                "<input id='ml-rename-input' type='text' class='ml-rename-input es-raised es-red-line es-text' value='A Main'/>");
            document->GetElementById("playlist-stage")->SetInnerRML(
                "<h2>Drill order</h2><div class='playlist-list'><div class='playlist-row'>"
                "<span class='playlist-num'>1</span><div class='playlist-thumb-box'></div>"
                "<div class='playlist-info'><div class='playlist-name'>A Main</div><div class='playlist-picks'>"
                "<div class='ml-step'><button class='ml-step-btn es-muted'>&lt;</button>"
                "<div class='ml-step-txt'><span class='ml-step-val es-text'>60 sec</span>"
                "<span class='ml-step-cap es-muted'>Lobby length</span></div>"
                "<button class='ml-step-btn es-muted'>&gt;</button></div>"
                "<button action='pl-copy' class='es-control'>Duplicate</button></div></div>"
                "<div class='playlist-actions'><div class='playlist-step'>"
                "<button action='pl-less' class='playlist-step-btn'><span>-</span></button>"
                "<span class='playlist-step-val'>1 round</span>"
                "<button action='pl-more' class='playlist-step-btn'><span>+</span></button></div>"
                "<button action='pl-play' class='es-control'>Play once</button></div>"
                "<button action='pl-remove' class='playlist-rm'><span>&#215;</span></button>"
                "</div><button action='pl-pick' class='playlist-addrow'>+ Add drill</button></div>");
            document->GetElementById("playlist-foot")->SetInnerRML(
                "<div class='ml-who'><div class='ml-title-row'>"
                "<input id='playlist-name' type='text' class='ml-rename-input es-raised es-red-line es-text' value='Warmup'/>"
                "</div></div><div class='ml-act'><button action='pl-edit' class='es-control'>Done</button>"
                "<button action='pl-share' class='es-control'>Share code</button>"
                "<button action='pl-delete' class='es-control'>Delete</button>"
                "<button action='pl-auto' class='es-control'>Auto next: On</button>"
                "<button action='pl-shuffle' class='es-control'>Shuffle: Off</button></div>");
            document->GetElementById("ml-tabs")->SetInnerRML(
                "<button class='ml-tab ml-tab-on' action='ml-type'>All</button>"
                "<button class='ml-tab' action='ml-type'>Pre-aim</button>"
                "<button class='ml-tab' action='ml-type'>Anti-flash</button>"
                "<button class='ml-tab' action='ml-type'>Angle holding</button>"
                "<button class='ml-tab' action='ml-type'>Scenarios</button>"
                "<button class='ml-tab' action='ml-type'>Fundamentals</button>");
        }
        if (name == "settings.rml") {
            document->SetClass("st-lab-page", true);
            document->GetElementById("st-body")->SetInnerRML(
                "<h2 class='st-section-title'>Mouse</h2>"
                "<div class='st-row'><span class='st-row-label es-text'>Sensitivity</span>"
                "<div class='st-ctrl'><input id='active-num-input' type='text' class='st-input es-input' value='0.30'/>"
                "<button action='num-cancel' class='es-control'>Cancel</button></div></div>"
                "<div class='st-columns st-media-columns st-chat-columns'><div class='st-col'>"
                "<div class='st-row st-chat-input-row'>"
                "<input id='chat-filter' class='st-chat-input es-input' type='text' value='spoiler'/>"
                "<button id='chat-add' class='es-control'>Add</button></div></div></div>");
        }
        if (name == "online.rml") {
            document->GetElementById("room-map")->SetInnerRML("<option selected='selected'>Ascent</option>");
            document->GetElementById("room-rank")->SetInnerRML("<option selected='selected'>Immortal</option>");
            document->GetElementById("room-weapon")->SetInnerRML("<option selected='selected'>Vandal</option>");
        }
        if (name == "duel_lobby.rml") {
            document->GetElementById("duel-settings")->SetInnerRML(
                "<div class='duel-settings'><div class='duel-settings-field'>"
                "<label for='party-map'>Map</label>"
                "<select class='es-control' id='party-map'><option selected='selected'>Ascent</option></select>"
                "</div><div class='duel-settings-field'><label for='party-freeze'>Freeze (s)</label>"
                "<div class='duel-timing-input'><input class='es-input' id='party-freeze' type='text' value='2'/>"
                "<span class='duel-timing-placeholder es-muted' aria-hidden='true'>Scene default</span>"
                "</div></div></div>");
        }
        if (name == "servers.rml") {
            document->GetElementById("directory-head")->SetInnerRML(
                "<div class='directory-row es-muted'><span class='directory-photo-slot'></span>"
                "<button id='test-server-sort' class='directory-label wide es-quiet'>Server</button>"
                "<span id='test-server-rules' class='rules directory-label'>Abilities</span>"
                "<span id='test-server-time' class='directory-label'>Time left</span></div>");
            document->GetElementById("server-list")->SetInnerRML(
                "<div class='directory-row'><span class='directory-photo-slot'></span>"
                "<span class='wide'>Arena</span><button class='directory-join es-control'>Join</button></div>");
        }
        if (name == "collection.rml") {
            document->GetElementById("col-info")->SetInnerRML(
                "<div class='col-actions'><button action='col-inspect-open' class='es-control'>Inspect</button></div>");
        }
        Rml::ElementList inputs;
        document->QuerySelectorAll(inputs, "input");
        for (auto* element : inputs) {
            auto* input = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(element);
            if (!input || !input->GetValue().empty()) continue;
            const auto type = element->GetAttribute<Rml::String>("type", "text");
            if (type == "text") input->SetValue("Example");
            if (type == "number") input->SetValue("12");
        }
        for (const auto size : {Rml::Vector2i{1280, 720}, {1920, 1080}, {2560, 1440}}) {
            INFO(size.x, "x", size.y);
            ui.render(size.x, size.y);
            check_controls(*document);
            if (name == "settings.rml") {
                auto* heading = document->QuerySelector("#st-body .st-section-title");
                auto* label = document->QuerySelector("#st-body .st-row-label");
                REQUIRE(heading);
                REQUIRE(label);
                CHECK(label->GetAbsoluteOffset(Rml::BoxArea::Content).x ==
                      heading->GetAbsoluteOffset(Rml::BoxArea::Content).x);
                auto* input = document->GetElementById("chat-filter");
                auto* add = document->GetElementById("chat-add");
                REQUIRE(input);
                REQUIRE(add);
                CHECK(input->GetBox().GetSize(Rml::BoxArea::Border).y ==
                      add->GetBox().GetSize(Rml::BoxArea::Border).y);
            }
            if (name == "results.rml") {
                check_horizontal_center(*document, "#btn-retry");
                check_horizontal_center(*document, "#btn-leave");
            } else if (name == "duel_summary.rml") {
                check_horizontal_center(*document, "#summary-leave");
            } else if (name == "servers.rml") {
                check_horizontal_center(*document, "#server-list .directory-join");
                check_directory_baselines(*document);
            } else if (name == "collection.rml") {
                check_horizontal_center(*document, "[action=col-inspect-open]");
            } else if (name == "duel_lobby.rml") {
                check_horizontal_center(*document, "#party-ready");
                auto* leave = document->QuerySelector("[action=leave-party]");
                auto* ready = document->GetElementById("party-ready");
                REQUIRE(leave);
                REQUIRE(ready);
                CHECK(leave->GetBox().GetSize(Rml::BoxArea::Border).y ==
                      ready->GetBox().GetSize(Rml::BoxArea::Border).y);
                auto* map = document->GetElementById("duel-map");
                auto* map_select = document->GetElementById("party-map");
                auto* freeze = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(
                    document->GetElementById("party-freeze"));
                auto* placeholder = document->QuerySelector(".duel-timing-placeholder");
                REQUIRE(map);
                REQUIRE(map_select);
                REQUIRE(freeze);
                REQUIRE(placeholder);
                const auto right = [](Rml::Element* element) {
                    return element->GetAbsoluteOffset(Rml::BoxArea::Border).x +
                           element->GetBox().GetSize(Rml::BoxArea::Border).x;
                };
                const auto map_select_size = map_select->GetBox().GetSize(Rml::BoxArea::Border);
                CHECK(map_select_size.x < 200.f);
                CHECK(freeze->GetBox().GetSize(Rml::BoxArea::Border) == map_select_size);
                CHECK(freeze->GetAbsoluteOffset(Rml::BoxArea::Border).y ==
                      map_select->GetAbsoluteOffset(Rml::BoxArea::Border).y);
                CHECK(right(freeze) <= right(map));
                CHECK_FALSE(placeholder->IsVisible(true));
                freeze->SetValue("");
                context.Update();
                CHECK(placeholder->IsVisible(true));
                freeze->SetValue("2");
                context.Update();
            }
            if (name == "lobby.rml") {
                Rml::ElementList tabs;
                document->QuerySelectorAll(tabs, "#ml-tabs .ml-tab");
                REQUIRE(tabs.size() == 6);
                for (auto* tab : tabs) {
                    CHECK(tab->GetAbsoluteOffset().y == tabs.front()->GetAbsoluteOffset().y);
                }
            }
            Rml::ElementList hoverable;
            document->QuerySelectorAll(hoverable, "*");
            for (auto* element : hoverable) {
                if (element->IsVisible(true)) element->SetPseudoClass("hover", true);
            }
            ui.render(size.x, size.y);
            check_controls(*document);
            for (auto* element : hoverable) element->SetPseudoClass("hover", false);
            if (name == "lobby.rml") {
                document->SetClass("home-active", true);
                auto* shelf = document->GetElementById("home-workshop");
                REQUIRE(shelf);
                shelf->SetClass("home-track-full", true);
                const int columns = size.x == 1280 ? 3 : size.x == 1920 ? 5 : 8;
                std::string cards;
                for (int i = 0; i < columns; ++i) cards += "<div class='home-drill' style='width:277px'></div>";
                shelf->SetInnerRML(cards);
                ui.render(size.x, size.y);
                const auto right = [](Rml::Element* element) {
                    return element->GetAbsoluteOffset(Rml::BoxArea::Border).x +
                           element->GetBox().GetSize(Rml::BoxArea::Border).x;
                };
                auto* arrow = document->QuerySelector("[action=home-page][shelf='1'][step='1']");
                auto* loadout = document->GetElementById("home-loadout-art")->GetParentNode();
                REQUIRE(arrow);
                REQUIRE(loadout);
                CHECK(std::abs(right(shelf->GetLastChild()) - right(arrow)) <= 1.f);
                CHECK(std::abs(right(shelf->GetLastChild()) - right(loadout)) <= 1.f);
                check_controls(*document->GetElementById("home-screen"));
                document->SetClass("home-active", false);
                document->SetClass("lab-playlists", true);
                auto* playlist_foot = document->GetElementById("playlist-foot");
                auto* playlist_stage = document->GetElementById("playlist-stage");
                playlist_foot->SetClass("hidden", false);
                playlist_stage->SetClass("hidden", false);
                ui.render(size.x, size.y);
                check_controls(*document->GetElementById("ml-new-playlist"));
                check_controls(*playlist_foot);
                check_controls(*playlist_stage);
                for (const auto* selector : {"[action=pl-play]", "[action=pl-edit]", "[action=pl-share]",
                                             "[action=pl-delete]", "[action=pl-auto]", "[action=pl-shuffle]"}) {
                    check_horizontal_center(*document, selector);
                }
                playlist_stage->SetClass("hidden", true);
                playlist_foot->SetClass("hidden", true);
                document->SetClass("lab-playlists", false);
                document->SetClass("updates-open", true);
                ui.render(size.x, size.y);
                check_controls(*document->GetElementById("updates-page"));
                document->SetClass("updates-open", false);
            }
        }
        document->Close();
        context.Update();
    }
    check_painted_control_heights(ui, *device.Get(), *gpu.Get(), *color.Get(), *target.Get());
}

TEST_CASE("RmlUi open selects fit the viewport and commit keyboard choices on Enter")
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto staged = stage_menu_data("open-selects");
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &gpu)));
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    const D3D11_TEXTURE2D_DESC desc{1920, 1080, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                   D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &target)));
    gpu->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    av::RmlContext ui(device.Get(), gpu.Get(), staged);
    auto& context = ui.context();
    aimval::MenuSelect input;
    int opened = 0;
    bool timed = false;
    for (const auto& entry : fs::directory_iterator(source / documents)) {
        if (entry.path().extension() != ".rml") continue;
        const auto name = entry.path().filename().string();
        auto* document = context.LoadDocument("ui/screens/" + name);
        REQUIRE(document);
        document->Show();
        if (name == "lobby.rml") {
            document->SetClass("lab-drills", true);
            document->SetClass("drills-duels-open", true);
        }
        if (name == "duel_lobby.rml") {
            document->GetElementById("duel-settings")->SetInnerRML(
                "<div class='duel-settings'><div class='duel-settings-field'>"
                "<select class='es-control' id='party-map'></select></div>"
                "<div class='duel-settings-field'><select class='es-control' id='party-weapon'></select></div>"
                "<div class='duel-settings-field'><select class='es-control' id='party-scenes'></select></div>"
                "<div class='duel-settings-field'><select class='es-control' id='party-bot'></select></div></div>");
        }
        if (name == "settings.rml") {
            document->GetElementById("st-body")->SetInnerRML(
                "<div class='st-tracer-column'><select class='es-control' id='tracer-frequency-vandal'></select></div>");
        }
        if (name == "creator.rml" || name == "valorant_import.rml") {
            auto select = document->CreateElement("select");
            select->SetId(name == "creator.rml" ? "creator-weapon" : "vi-profile");
            select->SetClass("es-control", true);
            document->GetElementById(name == "creator.rml" ? "creator-props" : "vi-body")
                ->AppendChild(std::move(select));
        }
        Rml::ElementList selects;
        document->QuerySelectorAll(selects, "select");
        for (auto* element : selects) {
            auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(element);
            REQUIRE(select);
            CAPTURE(name);
            CAPTURE(select->GetId());
            if (name == "lobby.rml") {
                const bool practice = select->GetId() == "practice-visibility";
                document->SetClass("practice-active", practice);
                const bool home = select->GetId() == "home-bot-rank";
                const bool drills = !practice && !home;
                document->SetClass("home-active", home);
                document->SetClass("lab-drills", drills);
                document->SetClass("drills-duels-open", drills);
            }
            // The line height already centers the text, so top padding pushes it down.
            CHECK(select->GetComputedValues().padding_top().value == 0.0f);
            if (name == "calibration_lab.rml") {
                Rml::ElementList pages;
                document->QuerySelectorAll(pages, ".cal-page");
                auto* page = select->Closest(".cal-page");
                for (auto* candidate : pages) candidate->SetClass("cal-hidden", candidate != page);
            }
            for (Rml::Element* ancestor = select; ancestor; ancestor = ancestor->GetParentNode()) {
                ancestor->SetClass("hidden", false);
                ancestor->SetClass("cal-hidden", false);
                ancestor->SetClass("is-hidden", false);
            }
            const bool map_art = select->GetId() == "overlay-map";
            const int option_count = map_art || name == "online.rml" ? 18 : 3;
            select->RemoveAll();
            for (int i = 0; i < option_count; ++i) {
                const auto value = std::to_string(i);
                select->Add(i == 2 ? "Very long choice that can wrap on a narrow field" : "Choice " + value, value);
            }
            Rml::Element* list = nullptr;
            for (int child = 0; child < select->GetNumChildren(true); ++child) {
                auto* element = select->GetChild(child);
                if (element->GetTagName() == "selectbox") list = element;
            }
            REQUIRE(list);
            for (const auto size : {Rml::Vector2i{1280, 720}, {1920, 1080}}) {
                CAPTURE(size.x);
                document->SetClass("es-ui-reduced-motion", timed);
                select->SetSelection(0);
                ui.render(size.x, size.y);
                select->Focus();
                REQUIRE(input.keydown(select, Rml::Input::KI_RETURN));
                ui.render(size.x, size.y);
                REQUIRE(select->IsSelectBoxVisible());
                CHECK(list->GetComputedValues().border_top_left_radius() == 14.f);
                CHECK(list->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top) == 8.f);
                CHECK(list->GetBox().GetEdge(Rml::BoxArea::Border, Rml::BoxEdge::Top) == 1.f);
                const auto position = list->GetAbsoluteOffset(Rml::BoxArea::Border);
                const auto bounds = list->GetBox().GetSize(Rml::BoxArea::Border);
                CHECK(position.x >= -1.f);
                CHECK(position.y >= -1.f);
                CHECK(position.x + bounds.x <= float(size.x) + 1.f);
                CHECK(position.y + bounds.y <= float(size.y) + 1.f);
                auto* first = select->GetOption(0);
                REQUIRE(first);
                CHECK(first->GetBox().GetSize(Rml::BoxArea::Border).y >=
                      (map_art ? 62.f : option_count >= 10 ? 36.f : 44.f));
                CHECK(first->GetComputedValues().border_top_left_radius() == 8.f);
                if (!timed) {
                    for (int frame = 0; frame < 4; ++frame) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        ui.render(size.x, size.y);
                    }
                    timed = true;
                }
                CHECK(list->GetComputedValues().opacity() == 1.f);
                CHECK_FALSE(list->GetComputedValues().transform());
                const auto first_pos = first->GetAbsoluteOffset(Rml::BoxArea::Border);
                const auto first_box = first->GetBox().GetSize(Rml::BoxArea::Border);
                if (first_pos.y >= position.y && first_pos.y + first_box.y <= position.y + bounds.y) {
                    const auto original = first->GetObserverPtr();
                    for (const auto x : {0.2f, 0.5f, 0.8f}) {
                        context.ProcessMouseMove(int(first_pos.x + first_box.x * x),
                                                 int(first_pos.y + first_box.y * 0.5f), 0);
                        ui.render(size.x, size.y);
                        CHECK(original.get() == select->GetOption(0));
                        CHECK(first->IsPseudoClassSet("hover"));
                    }
                }
                CHECK(input.keydown(select, Rml::Input::KI_DOWN));
                CHECK(select->GetOption(1)->IsClassSet("menu-option-active"));
                CHECK(select->GetValue() == "0");
                CHECK(input.dismiss(select));
                CHECK_FALSE(select->IsSelectBoxVisible());
                CHECK_FALSE(input.dismiss(select));
                CHECK(select->GetValue() == "0");
                REQUIRE(input.keydown(select, Rml::Input::KI_RETURN));
                ui.render(size.x, size.y);
                CHECK(input.keydown(select, Rml::Input::KI_DOWN));
                CHECK(input.keydown(select, Rml::Input::KI_RETURN));
                CHECK(select->GetValue() == "1");
                CHECK_FALSE(select->IsSelectBoxVisible());
                ++opened;
            }
        }
        document->Close();
        context.Update();
    }
    CHECK(opened >= 38);

    const auto check_picker = [&](const char* name, const char* id, const char* choices,
                                  float radius, float padding, float row_height) {
        CAPTURE(id);
        auto* document = context.LoadDocument(std::string("ui/screens/") + name);
        REQUIRE(document);
        document->Show();
        document->SetClass("lab-drills", std::string_view(name) == "lobby.rml");
        auto* picker = document->GetElementById(id);
        REQUIRE(picker);
        if (choices) picker->SetInnerRML(choices);
        for (const auto size : {Rml::Vector2i{1280, 720}, {1920, 1080}}) {
            CAPTURE(size.x);
            document->SetClass("es-ui-reduced-motion", size.x == 1280);
            document->SetClass("es-ui-performance", size.x == 1920);
            ui.render(size.x, size.y);
            CHECK_FALSE(picker->IsVisible(true));
            picker->SetClass("hidden", false);
            ui.render(size.x, size.y);
            REQUIRE(picker->IsVisible(true));
            const auto position = picker->GetAbsoluteOffset(Rml::BoxArea::Border);
            const auto box = picker->GetBox().GetSize(Rml::BoxArea::Border);
            CHECK(position.x >= -1.f);
            CHECK(position.y >= -1.f);
            CHECK(position.x + box.x <= size.x + 1.f);
            CHECK(position.y + box.y <= size.y + 1.f);
            CHECK(picker->GetComputedValues().opacity() == 1.f);
            CHECK_FALSE(picker->GetComputedValues().transform());
            if (choices) {
                CHECK(picker->GetComputedValues().border_top_left_radius() == radius);
                CHECK(picker->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top) == padding);
                CHECK(picker->GetBox().GetEdge(Rml::BoxArea::Border, Rml::BoxEdge::Top) == 1.f);
                auto* row = picker->QuerySelector("button");
                REQUIRE(row);
                const auto row_position = row->GetAbsoluteOffset(Rml::BoxArea::Border);
                const auto row_size = row->GetBox().GetSize(Rml::BoxArea::Border);
                CHECK(row_size.y >= row_height);
                const auto original = row->GetObserverPtr();
                for (const auto x : {0.3f, 0.7f}) {
                    context.ProcessMouseMove(int(row_position.x + row_size.x * x),
                                             int(row_position.y + row_size.y * 0.5f), 0);
                    ui.render(size.x, size.y);
                    CHECK(original.get() == picker->QuerySelector("button"));
                    CHECK(row->IsPseudoClassSet("hover"));
                }
            }
            picker->SetClass("hidden", true);
        }
        document->Close();
        context.Update();
    };
    check_picker("lobby.rml", "ml-sort-menu", "<button class='ml-sort-opt es-soft'>Recommended</button>",
                 14.f, 8.f, 44.f);
    check_picker("lobby.rml", "ml-gun-popup",
                 "<div class='ml-gun-cols'><div class='ml-gun-col'>"
                 "<button class='ml-gun-opt es-control'>Vandal</button></div></div>",
                 14.f, 18.f, 40.f);
    check_picker("lobby.rml", "ml-picker", nullptr, 0.f, 0.f, 0.f);
    check_picker("collection.rml", "col-weapon-options", "<button class='es-control'>Vandal</button>",
                 14.f, 8.f, 36.f);

    constexpr D3D11_TEXTURE2D_DESC pixel_desc{1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sample;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&pixel_desc, nullptr, &sample)));
    for (const auto theme_name : {"AimVal Red", "Light"}) {
        CAPTURE(std::string_view(theme_name));
        const auto& theme = aimval::resolve_theme(theme_name, true);
        ui.set_asset_filter([&theme](std::string_view name, std::string content) {
            return aimval::themed_asset(name, std::move(content), theme);
        });
        auto* document = context.LoadDocument("ui/screens/online.rml");
        REQUIRE(document);
        document->SetClass("es-ui-reduced-motion", true);
        document->GetElementById("room-weapon-field")->SetClass("hidden", false);
        document->Show();
        auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document->GetElementById("room-weapon"));
        REQUIRE(select);
        for (int option = 0; option < 13; ++option) {
            select->Add("Weapon " + std::to_string(option), std::to_string(option));
        }
        select->SetSelection(0);
        ui.render(1920, 1080);
        select->Focus();
        REQUIRE(input.keydown(select, Rml::Input::KI_RETURN));
        ui.render(1920, 1080);
        input.position_shadow();
        ui.render(1920, 1080);

        Rml::Element* panel = nullptr;
        for (int i = 0; i < select->GetNumChildren(true); ++i) {
            auto* element = select->GetChild(i);
            if (element->GetTagName() == "selectbox") panel = element;
        }
        REQUIRE(panel);
        const auto point = panel->GetAbsoluteOffset(Rml::BoxArea::Border) +
                           panel->GetBox().GetSize(Rml::BoxArea::Border) * 0.5f;
        REQUIRE(point.x >= 0.f);
        REQUIRE(point.x < 1920.f);
        REQUIRE(point.y >= 0.f);
        REQUIRE(point.y < 1080.f);
        const auto x = static_cast<UINT>(point.x), y = static_cast<UINT>(point.y);
        const D3D11_BOX region{x, y, 0, x + 1, y + 1, 1};
        gpu->CopySubresourceRegion(sample.Get(), 0, 0, 0, 0, color.Get(), 0, &region);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        REQUIRE(SUCCEEDED(gpu->Map(sample.Get(), 0, D3D11_MAP_READ, 0, &pixels)));
        const auto* rgb = static_cast<const unsigned char*>(pixels.pData);
        const auto fill = panel->GetComputedValues().background_color();
        CHECK(int(rgb[0]) == int(fill.red));
        CHECK(int(rgb[1]) == int(fill.green));
        CHECK(int(rgb[2]) == int(fill.blue));
        gpu->Unmap(sample.Get(), 0);
        document->Close();
        context.Update();
    }
}

TEST_CASE("Duel drawer motion reverses from its visible position")
{
    using namespace aimval::lobby_motion;
    Eased draw;
    aim(draw, 0.0, 1.0, duels_slide, panel_ease);
    const double visible = draw.value(duels_slide / 2, panel_ease);
    CHECK(visible > 0.0);
    CHECK(visible < 1.0);
    aim(draw, duels_slide / 2, 0.0, duels_slide, panel_ease);
    CHECK(draw.value(duels_slide / 2, panel_ease) == doctest::Approx(visible));
    CHECK(draw.value(1.0, panel_ease) == 0.0);
    aim(draw, 1.0, 1.0, 0.0, panel_ease);
    CHECK(draw.value(1.0, panel_ease) == 1.0);
    CHECK_FALSE(draw.moving(1.0));
}

TEST_CASE("RmlUi accepts the styles in every native menu document")
{
    const auto source = fs::path(AV_TEST_SOURCE_ROOT);
    const auto staged = stage_menu_data("menu-styles");
    const auto trace = staged.parent_path() / "stylesheet.log";
    REQUIRE(av::set_log_file(trace));
    const auto start = fs::file_size(trace);

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &gpu)));
    av::RmlContext ui(device.Get(), gpu.Get(), staged);
    for (const auto& entry : fs::directory_iterator(source / documents)) {
        if (entry.path().extension() != ".rml") continue;
        const auto name = entry.path().filename().string();
        INFO(name);
        auto* document = ui.context().LoadDocument("ui/screens/" + name);
        REQUIRE(document);
        document->Close();
        ui.context().Update();
    }

    std::ifstream messages(trace, std::ios::binary);
    REQUIRE(messages.seekg(static_cast<std::streamoff>(start)));
    for (std::string line; std::getline(messages, line);) {
        const bool rejected = line.find("Syntax error parsing") != std::string::npos ||
            line.find("Invalid selector") != std::string::npos ||
            line.find("Invalid property declaration") != std::string::npos ||
            line.find("no value while parsing property declaration") != std::string::npos;
        CHECK_MESSAGE(!rejected, line);
    }
}
