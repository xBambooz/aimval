SpatialLightingSample StaticMap::Impl::sample_spatial(const Float3& point) const
{
    SpatialLightingSample sample;
    sample.position = point;
    return sample;
}
