std::vector<Atlas> read_atlases(const assets::Pack&, const json&) { return {}; }

assets::Texture prefilter_lightmap_charts(const assets::Texture& source, const json&, int, bool, int)
{
    return source;
}
