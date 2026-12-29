// View instancing: one draw makes two views. The vertex shader tells them apart by SV_ViewID, and
// the pipeline sends the first to layer 0 of a texture array and the second to layer 1.
float4 VSMain(uint id : SV_VertexID, uint view : SV_ViewID, out float4 color : COLOR) : SV_Position {
    color = view == 0 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);
    const float2 corner = float2((id << 1) & 2, id & 2);
    return float4(corner * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position, float4 color : COLOR) : SV_Target {
    return color;
}
