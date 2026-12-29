// Dual-source blending: the pixel shader gives a colour and a second colour that the blend uses as
// a factor. With the source one and the destination scaled by the second colour, the result is
// colour + destination * second.
struct Output {
    float4 color : SV_Target0;
    float4 factor : SV_Target1;
};

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

Output PSMain() {
    Output o;
    o.color = float4(0.25, 0.25, 0.25, 1.0);
    o.factor = float4(0.5, 0.25, 1.0, 1.0);
    return o;
}
