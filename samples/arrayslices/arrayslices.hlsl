RWTexture2DArray<float4> g_output : register(u0);

[numthreads(4, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    // The view starts at layer 1 of mip 1, so index 1 is layer 2 of the texture.
    g_output[uint3(id.x, id.y, 1)] = float4(id.x * 16 / 255.0, id.y * 16 / 255.0, 100 / 255.0, 1.0);
}
