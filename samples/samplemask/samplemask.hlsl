// A full-screen triangle, and a pixel shader that paints it red.
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 at = float2((id << 1) & 2, id & 2);
    return float4(at * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(1, 0, 0, 1);
}
