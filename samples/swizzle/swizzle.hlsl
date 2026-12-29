// Reads the one texel of a texture through four views that map its components differently.
Texture2D<float4> Identity : register(t0);
Texture2D<float4> BlueFirst : register(t1);
Texture2D<float4> Forced : register(t2);
Texture2D<float4> AllRed : register(t3);
RWStructuredBuffer<float> Output : register(u0);

[numthreads(1, 1, 1)]
void CSMain() {
    const int3 at = int3(0, 0, 0);
    const float4 a = Identity.Load(at);
    const float4 b = BlueFirst.Load(at);
    const float4 c = Forced.Load(at);
    const float4 d = AllRed.Load(at);
    Output[0] = a.r;  Output[1] = a.g;  Output[2] = a.b;  Output[3] = a.a;
    Output[4] = b.r;  Output[5] = b.g;  Output[6] = b.b;  Output[7] = b.a;
    Output[8] = c.r;  Output[9] = c.g;  Output[10] = c.b; Output[11] = c.a;
    Output[12] = d.r; Output[13] = d.g; Output[14] = d.b; Output[15] = d.a;
}
