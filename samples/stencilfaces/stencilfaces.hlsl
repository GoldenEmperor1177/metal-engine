// Two quads side by side, the left one wound counter-clockwise and the right one clockwise, so
// that with counter-clockwise as the front they are a front and a back face. The pixel shader
// gives the color from root constants.
cbuffer Paint : register(b0) {
    float4 Color;
};

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    // The corners of a quad, as two triangles: 0 1 2 and 2 1 3.
    const uint corner_of[6] = {0, 1, 2, 2, 1, 3};
    const uint quad = id / 6;
    const uint corner = corner_of[id % 6];
    float2 at = float2(corner & 1, corner >> 1);
    // The right quad is mirrored in x, which reverses the winding of its triangles.
    const float x0 = quad == 0 ? -1.0 : 1.0;
    const float x1 = quad == 0 ? 0.0 : 0.0;
    const float x = lerp(x0, x1, at.x);
    return float4(x, lerp(-1.0, 1.0, at.y), 0.0, 1.0);
}

float4 PSMain() : SV_Target {
    return Color;
}
