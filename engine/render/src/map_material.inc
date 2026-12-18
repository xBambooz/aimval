MaterialDraw StaticMap::Impl::material(const assets::Material& src, const Atlas*,
                                       const std::array<ID3D11ShaderResourceView*, 3>&,
                                       bool, bool, std::optional<bool> two_sided_override,
                                       bool)
{
    MaterialDraw draw;
    MaterialConstants data;
    data.base_color = src.base_color;
    data.emissive[3] = src.alpha_cutoff;
    const auto& slot = src.base_color_texture;
    if (slot.texture < textures.size()) {
        draw.views[0] = textures[slot.texture].legacy.Get();
        draw.valorant_views[0] = draw.views[0];
        data.flags[0] = 1;
    }
    data.slots[0] = {{slot.scale[0], slot.scale[1], slot.offset[0], slot.offset[1]},
                     {std::cos(slot.rotation), std::sin(slot.rotation), float(slot.uv_set), 0}};
    draw.samplers[0] = sampler(device.Get(), samplers, slot);
    draw.blend = src.alpha_mode == assets::AlphaMode::blend ? 1 : 0;
    draw.mask = src.alpha_mode == assets::AlphaMode::mask;
    draw.two_sided = two_sided_override.value_or(src.double_sided || draw.mask || draw.blend);
    data.flags[1] = draw.blend;
    draw.constants = make_buffer(device.Get(), D3D11_BIND_CONSTANT_BUFFER, sizeof(data), &data);
    return draw;
}
