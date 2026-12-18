Lighting read_lighting(const json&)
{
    Lighting light;
    light.sun.direction = {.3f, .8f, .5f};
    light.sun.color = {1, 1, 1};
    light.sun.intensity = .55f;
    return light;
}
