TextureCube<float4> g_cube : register(t0);
Texture2DArray<float4> g_layers : register(t1);
SamplerState g_sampler : register(s0);
RWStructuredBuffer<float4> g_out : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    // One direction per cube face, in the order the faces are stored: +X, -X, +Y, -Y, +Z, -Z.
    const float3 directions[6] = {float3(1, 0, 0),  float3(-1, 0, 0), float3(0, 1, 0),
                                  float3(0, -1, 0), float3(0, 0, 1),  float3(0, 0, -1)};
    for (uint face = 0; face < 6; ++face) {
        g_out[face] = g_cube.SampleLevel(g_sampler, directions[face], 0);
    }
    for (uint layer = 0; layer < 3; ++layer) {
        g_out[6 + layer] = g_layers.SampleLevel(g_sampler, float3(0.5, 0.5, layer), 0);
    }
}
