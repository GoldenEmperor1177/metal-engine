// The same register numbers in several register spaces, bound every way there is: root constants,
// root views, a descriptor table, a static sampler and an array of textures with no upper bound.
cbuffer First : register(b0, space0) {
    float first;
};
cbuffer Second : register(b0, space1) {
    float second;
};
StructuredBuffer<float> root_buffer : register(t0, space2);
StructuredBuffer<float> table_buffer : register(t0, space3);
Texture2D<float4> table_texture : register(t0, space4);
SamplerState linear_sampler : register(s0, space5);
RWStructuredBuffer<float> output : register(u0, space6);
Texture2D<float4> bindless[] : register(t0, space7);

[numthreads(1, 1, 1)]
void CSMain() {
    output[0] = first;
    output[1] = second;
    output[2] = root_buffer[1];
    output[3] = table_buffer[2];
    const float4 texel = table_texture.SampleLevel(linear_sampler, float2(0.5, 0.5), 0);
    output[4] = texel.r;
    output[5] = texel.g;
    output[6] = bindless[0].SampleLevel(linear_sampler, float2(0.5, 0.5), 0).r;
    output[7] = bindless[2].SampleLevel(linear_sampler, float2(0.5, 0.5), 0).g;
}
