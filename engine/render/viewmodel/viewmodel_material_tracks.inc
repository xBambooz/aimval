vm::MaterialTrack vm::material_track(const nlohmann::json&) { return {}; }
std::optional<float> vm::MaterialTrack::sample(float) const { return std::nullopt; }
