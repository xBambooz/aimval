std::vector<Material> materials_from(ID3D11Device* gpu, ViewTextures& textures,
                                     const assets::Pack& source_pack, const json& spec,
                                     const json& overrides, bool = false)
{
    std::vector<Material> result;
    const auto text = [](const json& entry, const char* key, std::string fallback = {}) {
        const auto it = entry.find(key);
        return it != entry.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
    };
    for (const auto& entry : overrides) {
        Material material;
        material.name = text(entry, "name");
        material.transparent = text(entry, "alphaMode") == "BLEND";
        if (const auto factor = entry.find("baseColorFactor"); factor != entry.end() && factor->is_array()) {
            material.tint = vector4(*factor);
        }
        const auto maps = entry.find("materialMaps");
        const auto map = text(entry, "colorMap", text(spec, "texture"));
        const auto& base = texture_from(gpu, textures, source_pack,
                                       maps != entry.end() ? text(*maps, "map", map) : map,
                                       true, {255, 255, 255, 255});
        material.textures[0] = material.valorant_textures[0] = base.legacy.Get();
        result.push_back(material);
    }
    return result;
}
