// A rasterizer ordered texture takes the fragments that cover one pixel in the order of their
// primitives: three overlapping triangles (instances) each fold their number into what is there.
// Any other order gives another number.
RasterizerOrderedTexture2D<float4> g_rov : register(u0);

struct Varying {
    float4 position : SV_Position;
    nointerpolation uint instance : INSTANCE;
};

Varying VSMain(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    const float2 p = float2((id << 1) & 2, id & 2);
    Varying v;
    v.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    v.instance = instance;
    return v;
}

float4 PSMain(Varying v) : SV_Target {
    const uint2 p = (uint2)v.position.xy;
    const float4 old = g_rov[p];
    g_rov[p] = old * 0.5 + float4(v.instance + 1, 0.0, 0.0, 1.0);
    return float4(0.0, 0.0, 0.0, 1.0);
}
