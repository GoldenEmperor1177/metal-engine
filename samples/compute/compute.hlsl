cbuffer Settings : register(b0) {
    uint g_scale;
    uint g_bias;
};

StructuredBuffer<uint> g_input : register(t0);
RWStructuredBuffer<uint> g_data : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    g_data[id.x] = g_input[id.x] * g_scale + g_bias;
}
