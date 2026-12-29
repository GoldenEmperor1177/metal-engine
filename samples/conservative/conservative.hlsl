// A triangle given in pixel coordinates of an 8 by 8 target, drawn in white with and without
// conservative rasterization.
cbuffer Triangle : register(b0) {
    float4 Corners[2]; // x, y of the first two corners, then the third
};

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 pixel = id == 0 ? Corners[0].xy : id == 1 ? Corners[0].zw : Corners[1].xy;
    return float4(pixel.x / 4.0 - 1.0, 1.0 - pixel.y / 4.0, 0.0, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(1, 1, 1, 1);
}
