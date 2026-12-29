// Draws one triangle into every layer of a texture array through a single layered render target
// view: the instance number picks the layer, and the layer picks the color.
struct VSOut {
    float4 position : SV_Position;
    uint layer : SV_RenderTargetArrayIndex;
};

VSOut VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    float2 corners[3] = {float2(-0.8, -0.8), float2(0.0, 0.8), float2(0.8, -0.8)};
    VSOut o;
    o.position = float4(corners[vertex], 0.0, 1.0);
    o.layer = instance;
    return o;
}

struct PSIn {
    float4 position : SV_Position;
    uint layer : SV_RenderTargetArrayIndex;
};

float4 PSMain(PSIn i) : SV_Target {
    const float3 colors[4] = {float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1), float3(1, 1, 0)};
    return float4(colors[i.layer & 3], 1.0);
}
