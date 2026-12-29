RWTexture2D<float4> g_output : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    // Every channel is a multiple of 4 over 255, so each stored byte is exactly 4 times its source.
    g_output[id.xy] = float4(id.x * 4 / 255.0, id.y * 4 / 255.0, (id.x ^ id.y) * 4 / 255.0, 1.0);
}
