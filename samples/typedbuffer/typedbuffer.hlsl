Buffer<float4> g_input : register(t0);
RWBuffer<uint> g_output : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    g_output[id.x] = uint(g_input[id.x].y) + id.x * 3;
}
