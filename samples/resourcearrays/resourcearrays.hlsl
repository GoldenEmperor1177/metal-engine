// Arrays of constant buffers, samplers, structured buffers and written buffers in descriptor tables, indexed by constants and by a
// value that arrives at run time.
struct Params {
    float4 v;
};
cbuffer Choice : register(b0) {
    uint index;
};
ConstantBuffer<Params> params[3] : register(b1);
Texture2D<float4> image : register(t0);
StructuredBuffer<float> numbers[3] : register(t1);
SamplerState samplers[2] : register(s0);
RWStructuredBuffer<float> output : register(u0);
RWStructuredBuffer<float> scratch[2] : register(u1);

[numthreads(1, 1, 1)]
void CSMain() {
    output[0] = params[index].v.x;
    output[1] = params[0].v.y + params[1].v.y;
    // Clamped at (2, 2) the texture's own color; a border sampler reads transparent black.
    output[2] = image.SampleLevel(samplers[0], float2(2, 2), 0).r;
    output[3] = image.SampleLevel(samplers[1], float2(2, 2), 0).r;
    output[4] = image.SampleLevel(samplers[index - 2], float2(2, 2), 0).r;
    output[5] = image.SampleLevel(samplers[index - 1], float2(2, 2), 0).r;
    output[6] = numbers[index][1];
    output[7] = numbers[0][0] + numbers[1][2];
    scratch[0][0] = 4;
    scratch[1][0] = 5;
    DeviceMemoryBarrierWithGroupSync();
    output[8] = scratch[0][0] + scratch[index - 1][0];
}
