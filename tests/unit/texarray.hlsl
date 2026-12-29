// Arrays of textures a shader indexes: one with no upper bound and one of four.
cbuffer Picks : register(b0) { uint pick; };
Texture2D Whole : register(t0);
Texture2D Many[] : register(t1);
Texture2D Few[4] : register(t10);
SamplerState Sampler : register(s0);
RWStructuredBuffer<float> Result : register(u0);

float4 PSMany(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return Whole.Sample(Sampler, uv) * Many[pick].Sample(Sampler, uv);
}
float4 PSFew(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return Few[pick].Sample(Sampler, uv);
}
[numthreads(1, 1, 1)]
void CSMany() {
    Result[0] = Many[pick].Load(int3(0, 0, 0)).x;
}

// A constant buffer indexed by a value the compiler does not know.
cbuffer Lights : register(b2) { float4 lights[8]; };
float4 PSIndexed(float4 p : SV_Position) : SV_Target {
    return lights[(uint)p.x % 8];
}
