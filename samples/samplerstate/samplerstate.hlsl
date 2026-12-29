// One texture read through samplers whose settings are easy to drop: a LOD bias, mirroring once,
// and a register that means something else in another stage.
cbuffer Case : register(b0) {
    uint Which;
};

Texture2D<float4> Source : register(t0);
SamplerState Biased : register(s0);
SamplerState Mirrored : register(s3);
SamplerState FromHeap : register(s4);
SamplerState PerStage : register(s5);

struct Vertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

Vertex VSMain(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id & 1) != 0 ? 2.0 : 0.0, (id & 2) != 0 ? 2.0 : 0.0);
    v.position = float4(v.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return v;
}

float4 PSMain(Vertex v) : SV_Target {
    const float2 between = float2(0.25, 0.5); // halfway between the first two columns
    switch (Which) {
    case 0:
        return Source.Sample(Biased, v.uv);
    case 1:
        return Source.Sample(FromHeap, v.uv);
    case 2:
        return Source.SampleLevel(Mirrored, float2(-0.375, 0.5), 0);
    case 3:
        return Source.SampleLevel(PerStage, float2(0.3, 0.5), 0);
    default:
        return Source.SampleLevel(FromHeap, between, 0);
    }
}
