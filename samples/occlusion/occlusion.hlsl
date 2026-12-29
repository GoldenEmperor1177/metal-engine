// A rectangle at a depth in one colour, from root constants. Used to draw, to occlude and to be
// counted by occlusion queries.
cbuffer Rectangle : register(b0) {
    float4 rect; // left, bottom, right, top in clip space
    float depth;
    float3 color;
};

float4 VSMain(uint vertex : SV_VertexID) : SV_Position {
    const float2 corner = float2(vertex & 1, vertex >> 1);
    return float4(lerp(rect.xy, rect.zw, corner), depth, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(color, 1.0);
}
