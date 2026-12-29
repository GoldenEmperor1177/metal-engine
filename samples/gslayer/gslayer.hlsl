// A geometry shader that picks the slice of a render target array and the viewport: one point in,
// a triangle covering the target out, written to slice 1.
struct VSOut {
    float4 position : SV_Position;
};

struct GSOut {
    float4 position : SV_Position;
    uint slice : SV_RenderTargetArrayIndex;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    return o;
}

[maxvertexcount(3)] void GSMain(point VSOut input[1], inout TriangleStream<GSOut> stream) {
    const float2 corners[3] = {float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0)};
    for (int i = 0; i < 3; ++i) {
        GSOut o;
        o.position = float4(corners[i], 0.0, 1.0);
        o.slice = 1;
        stream.Append(o);
    }
}

float4 PSMain(GSOut input) : SV_Target {
    return float4(1.0, 0.5, 0.25, 1.0);
}
