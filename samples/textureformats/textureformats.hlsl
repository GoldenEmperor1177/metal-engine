// Reads the first texel of a texture and stores it as four floats.
Texture2D<float4> Floats : register(t0);
Texture2D<uint4> Integers : register(t0);
RWStructuredBuffer<float4> Output : register(u0);

[numthreads(1, 1, 1)]
void CSFloat() {
    Output[0] = Floats.Load(int3(0, 0, 0));
}

[numthreads(1, 1, 1)]
void CSUint() {
    Output[0] = float4(Integers.Load(int3(0, 0, 0)));
}
