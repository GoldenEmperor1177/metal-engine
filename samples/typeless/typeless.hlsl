// Reads two typeless depth textures and one typeless color texture, the last both ways.
Texture2D<float> Depth32 : register(t0);
Texture2D<float> Depth16 : register(t1);
Texture2D<float4> Linear : register(t2);
Texture2D<float4> Srgb : register(t3);
RWStructuredBuffer<float> Output : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint base = (id.y * 8 + id.x) * 4;
    const int3 at = int3(id.xy, 0);
    Output[base + 0] = Depth32.Load(at);
    Output[base + 1] = Depth16.Load(at);
    Output[base + 2] = Linear.Load(at).r;
    Output[base + 3] = Srgb.Load(at).r;
}
