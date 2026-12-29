// A triangle without a vertex buffer, and a compute shader that reads every sample of the
// multisampled color and depth targets it was drawn into, plus a single-sample depth texture.
float4 VSMain(uint vertex : SV_VertexID) : SV_Position {
    const float2 corners[3] = {float2(-0.8, -0.7), float2(0.05, 0.85), float2(0.75, -0.55)};
    return float4(corners[vertex], 0.25, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(1.0, 0.0, 0.0, 1.0);
}

Texture2DMS<float4> Color : register(t0);
Texture2DMS<float> Depth : register(t1);
Texture2D<float> Single : register(t2);
RWStructuredBuffer<uint> Output : register(u0);

// Nine values a pixel: four packed colors, four depth bit patterns, one single-sample depth.
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint base = (id.y * 64 + id.x) * 9;
    for (uint s = 0; s < 4; ++s) {
        const uint4 c = (uint4)round(Color.Load(id.xy, s) * 255.0);
        Output[base + s] = c.r | (c.g << 8) | (c.b << 16) | (c.a << 24);
        Output[base + 4 + s] = asuint(Depth.Load(id.xy, s));
    }
    Output[base + 8] = asuint(Single.Load(int3(id.xy, 0)));
}
