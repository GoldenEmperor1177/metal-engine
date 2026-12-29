Texture3D<uint> g_volume : register(t0);
Texture1D<uint> g_line : register(t1);
Texture3D<float> g_lut : register(t2);
SamplerState g_sampler : register(s0);
RWTexture3D<uint> g_written : register(u0);
RWStructuredBuffer<uint> g_out : register(u1);

[numthreads(8, 4, 4)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x + 8 * (id.y + 4 * id.z);
    g_out[i] = g_volume.Load(int4(id, 0));
    g_written[id] = i + 1000;
    if (i < 16) {
        g_out[128 + i] = g_line.Load(int2(i, 0));
    }
    if (i == 1) {
        // The center of a 2 x 2 x 2 volume averages its eight texels; a corner is its own texel.
        g_out[147] = asuint(g_lut.SampleLevel(g_sampler, float3(0.5, 0.5, 0.5), 0));
        g_out[148] = asuint(g_lut.SampleLevel(g_sampler, float3(0.25, 0.25, 0.25), 0));
        g_out[149] = asuint(g_lut.SampleLevel(g_sampler, float3(0.75, 0.25, 0.75), 0));
    }
    if (i == 0) {
        uint w, h, d;
        g_volume.GetDimensions(w, h, d);
        g_out[144] = w;
        g_out[145] = h;
        g_out[146] = d;
    }
}

// A triangle that covers the whole target, in red.
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(1.0, 0.0, 0.0, 1.0);
}
