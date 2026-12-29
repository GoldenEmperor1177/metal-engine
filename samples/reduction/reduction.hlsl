// Filtering that takes the least or the greatest of the texels instead of their average. A texture of
// two texels, 0.2 and 0.8, is read halfway between them through three samplers: one in a table that
// takes the greatest, one in a table that averages, and a static one that takes the least.
Texture2D<float> source : register(t0);
SamplerState greatest : register(s0);
SamplerState average : register(s1);
SamplerState least : register(s2);
RWStructuredBuffer<float> results : register(u0);

[numthreads(1, 1, 1)]
void CSMain() {
    const float2 middle = float2(0.5, 0.5);
    results[0] = source.SampleLevel(greatest, middle, 0);
    results[1] = source.SampleLevel(average, middle, 0);
    results[2] = source.SampleLevel(least, middle, 0);
}
