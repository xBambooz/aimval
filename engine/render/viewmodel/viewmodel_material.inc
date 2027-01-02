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
        material.additive = entry.value("additive", false);
        if (const auto factor = entry.find("baseColorFactor"); factor != entry.end() && factor->is_array()) {
            material.tint = vector4(*factor);
        }
        if (entry.contains("roughness") || entry.contains("metalness") || entry.contains("envMapIntensity")) {
            material.values = {
                entry.value("roughness", 1.f),
                entry.value("metalness", 0.f),
                entry.value("envMapIntensity", 1.5f),
                0.f};
        }
        if (const auto ef = entry.find("emissiveFactor"); ef != entry.end() && ef->is_array() && ef->size() >= 3) {
            material.emissive = {ef->at(0).get<float>(), ef->at(1).get<float>(), ef->at(2).get<float>(), 1.f};
        }
        const auto maps = entry.find("materialMaps");
        const auto map = text(entry, "colorMap", text(spec, "texture"));
        const auto& base = texture_from(gpu, textures, source_pack,
                                       maps != entry.end() ? text(*maps, "map", map) : map,
                                       true, {255, 255, 255, 255});
        material.textures[0] = material.valorant_textures[0] = base.legacy.Get();

        const auto nrm_name = text(entry, "normalMap", maps != entry.end() ? text(*maps, "normalMap") : "");
        if (!nrm_name.empty()) {
            const auto& nrm = texture_from(gpu, textures, source_pack, nrm_name, false, {128, 128, 255, 255});
            material.textures[1] = material.valorant_textures[1] = nrm.legacy.Get();
        }
        const auto orm_name = text(entry, "ormMap", maps != entry.end() ? text(*maps, "ormMap") : "");
        if (!orm_name.empty()) {
            const auto& orm = texture_from(gpu, textures, source_pack, orm_name, false, {255, 255, 255, 255});
            material.textures[2] = material.valorant_textures[2] = orm.legacy.Get();
        }
        const auto em_name = text(entry, "emissiveMap", maps != entry.end() ? text(*maps, "emissiveMap") : "");
        if (!em_name.empty()) {
            const auto& em = texture_from(gpu, textures, source_pack, em_name, true, {0, 0, 0, 255});
            material.textures[3] = material.valorant_textures[3] = em.legacy.Get();
        }
        result.push_back(material);
    }
    return result;
}
