R"(
float4 barrier_ps(Vertex vertex) : SV_TARGET {
    return float4(0.72, 0.76, 0.80, vertex.color.a);
}
)"
