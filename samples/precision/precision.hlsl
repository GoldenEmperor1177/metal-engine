// 16-bit arithmetic: half floats, 16-bit integers and the minimum precision types.
StructuredBuffer<float> g_in : register(t0);
RWStructuredBuffer<float> g_out : register(u0);

#ifdef HALF
[numthreads(64, 1, 1)]
void CSHalf(uint id : SV_DispatchThreadID) {
    float16_t a = (float16_t)g_in[id];
    float16_t b = a * (float16_t)2.5 + (float16_t)0.5;
    uint16_t i = (uint16_t)id;
    int16_t s = (int16_t)i - (int16_t)3;
    g_out[id] = (float)b + (float)s;
}
#endif

[numthreads(64, 1, 1)]
void CSMin(uint id : SV_DispatchThreadID) {
    min16float a = (min16float)g_in[id];
    min16int k = (min16int)id;
    g_out[id] = (float)(a * (min16float)2.0 + (min16float)k);
}
