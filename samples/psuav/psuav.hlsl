// A pixel shader that writes unordered access views: it counts the pixels it shades, counts them
// again by column, and writes a texture.
RWStructuredBuffer<uint> g_counts : register(u0);
RWTexture2D<float4> g_picture : register(u1);

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position) : SV_Target {
    const uint2 p = (uint2)position.xy;
    InterlockedAdd(g_counts[0], 1);
    InterlockedAdd(g_counts[1 + (p.x & 7)], 1);
    g_picture[p] = float4(p.x / 63.0, p.y / 63.0, 0.5, 1.0);
    return float4(0.0, 0.0, 0.0, 1.0);
}
