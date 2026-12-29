// The values the hardware hands a shader, each turned into a colour: the vertex and instance
// numbers (which in Direct3D 12 do not include the draw's start values), the primitive number,
// the face a triangle shows and the pixel position. No vertex buffer: the triangles are placed
// from the numbers alone, in cells of a grid.
cbuffer Draw : register(b0) {
    uint FirstCell;
    uint BackFacing;
    uint2 padding;
};

struct PSInput {
    float4 position : SV_Position;
    nointerpolation uint2 ids : IDS;
};

PSInput VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    uint corner = vertex % 3;
    if (BackFacing != 0 && corner != 0) {
        corner = 3 - corner;
    }
    const float2 corners[3] = {float2(0.05, 0.05), float2(0.5, 0.95), float2(0.95, 0.05)};
    const uint cell = FirstCell + vertex / 3 + instance * 2;
    const float2 at = float2(cell % 4, cell / 4) + corners[corner];
    PSInput output;
    output.position = float4(at.x / 2.0 - 1.0, at.y / 1.5 - 1.0, 0, 1);
    output.ids = uint2(vertex, instance);
    return output;
}

float4 PSMain(PSInput input, uint primitive : SV_PrimitiveID, bool front : SV_IsFrontFace)
    : SV_Target {
    float4 color = float4(input.ids.x * 40 / 255.0, (input.ids.y * 96 + primitive * 48) / 255.0,
                          front ? 1.0 : 64 / 255.0, 1);
    const uint2 pixel = uint2(input.position.xy);
    if ((pixel.x / 8 + pixel.y / 8) % 2 != 0) {
        color.rgb *= 0.5;
    }
    return color;
}
