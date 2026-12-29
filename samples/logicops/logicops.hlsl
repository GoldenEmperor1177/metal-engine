// A full-screen triangle painted with one color, drawn over another by each of the 16 logic
// operations.
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 at = float2((id << 1) & 2, id & 2);
    return float4(at * 2.0 - 1.0, 0.0, 1.0);
}

uint4 PSMain() : SV_Target {
    return uint4(240, 60, 15, 240);
}
