// Offscreen fixture for the native title renderer. Set AIMVAL_TEST_MATCH_TITLE_SHOTS
// to an output directory and run aimval --shot <map> 0 --shot-size 1920x1080.
void capture_match_titles(const fs::path& directory, Offscreen& output, const fs::path& root,
                          unsigned width, unsigned height)
{
    fs::create_directories(directory);
    ComPtr<ID3D11Resource> color;
    output.target->GetResource(&color);
    ComPtr<ID3D11Texture2D> texture;
    require(color.As(&texture), "Get title capture texture");
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.BindFlags = 0;
    ComPtr<ID3D11Texture2D> background;
    require(output.device->CreateTexture2D(&desc, nullptr, &background), "Save title capture background");
    output.context->OMSetRenderTargets(0, nullptr, nullptr);
    output.context->CopyResource(background.Get(), texture.Get());

    IngameHud hud(output.device.Get(), root);
    IngameHudData viewport;
    const auto frame = [&](const MatchTitle& title, const IngameHudData& data,
                           int milliseconds, const char* name = nullptr) {
        output.context->OMSetRenderTargets(0, nullptr, nullptr);
        output.context->CopyResource(texture.Get(), background.Get());
        hud.draw(output.context.Get(), output.target.Get(), width, height,
                 data, title, true, milliseconds / 1000.);
        if (name) {
            const auto file = std::format("{}-{:04d}ms.png", name, milliseconds);
            save_png(directory / file, output.pixels(), width, height);
        }
    };

    using Kind = MatchTitleKind;
    frame({Kind::map_queued, "Stage changed", "New loadouts available"}, viewport, 0);
    frame({Kind::map_queued, "Stage changed", "New loadouts available"}, viewport, 400, "reference");
    for (int step = 0; step <= 21; ++step)
        frame({Kind::waiting, "Stage changed", "New loadouts available"}, viewport,
              500 + step * 50 / 3, "stage-intro");
    for (int step = 0; step <= 21; ++step)
        frame({}, viewport, 1000 + step * 50 / 3, "stage-outro");
    const MatchTitle waiting{Kind::waiting, "Waiting for opponent"};
    frame(waiting, viewport, 1500);
    for (const int ms : {1533, 1550, 1567, 1583, 1617, 1667, 1733}) frame(waiting, viewport, ms, "waiting-intro");
    frame(waiting, viewport, 1950, "waiting-held");
    frame({}, viewport, 2000);
    for (const int ms : {2083, 2167, 2250, 2300}) frame({}, viewport, ms, "waiting-outro");

    frame({Kind::respawning, "Respawning", "3.2 s"}, viewport, 2400);
    frame({Kind::respawning, "Respawning", "2.9 s"}, viewport, 2800, "respawning");
    frame({Kind::paused, "Paused"}, viewport, 2900);
    frame({Kind::paused, "Paused"}, viewport, 3300, "paused");
    const MatchTitle matched{Kind::waiting, "Waiting for opponent",
                             "An exceptionally long opponent name with wide characters to check "
                             "all the available space in the match title"};
    frame(matched, viewport, 3400);
    frame(matched, viewport, 3800, "waiting-long-name");

    auto wave = viewport;
    wave.active = true;
    wave.show_round_status = false;
    wave.hide_round_timer = true;
    wave.hide_ammo = true;
    wave.waves.emplace();
    wave.waves->phase = av::sim::DrillWaves::Phase::live;
    wave.waves->wave = 2;
    wave.waves->waves = 5;
    wave.waves->group = 2;
    wave.waves->groups = 3;
    wave.waves->play = 1;
    wave.waves->plays = 2;
    wave.waves->round = 2;
    frame({}, wave, 3900);
    frame({}, wave, 4300, "wave");

    // A live Duel's score wings, timer, killfeed side and ammo under the title.
    auto duel = viewport;
    duel.active = true;
    duel.show_scores = true;
    duel.left_score = 7;
    duel.right_score = 5;
    duel.timer_seconds = 42.;
    duel.health = 100;
    duel.armor = 50;
    duel.magazine = 25;
    duel.magazine_size = 25;
    duel.reserve = 75;
    duel.ally_portraits.resize(1);
    duel.enemy_portraits.resize(1);
    const MatchTitle vote{Kind::skip_vote, "Skip vote 1/2"};
    frame(vote, duel, 4500);
    frame(vote, duel, 4900, "duel-live");
}
