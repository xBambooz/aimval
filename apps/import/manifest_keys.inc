// The plain build does not check manifest keys.
std::vector<std::string> unread_manifest_keys(const nlohmann::json&) { return {}; }
