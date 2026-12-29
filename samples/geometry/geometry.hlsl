// A point list drawn as quads by a geometry shader. Every point with an alpha above one half
// becomes a quad of two triangles in one strip, and those with an odd primitive number also get a
// smaller quad of their own, in a second strip, so that both emitting and restarting a strip are
// used. The size comes from root constants only the geometry shader sees.
cbuffer Params : register(b0) {
    float size;
    float3 padding;
};

struct VSIn {
    float2 position : POSITION;
    float4 color : COLOR;
};

struct VSOut {
    float4 position : SV_Position;
    float4 color : COLOR;
};

struct GSOut {
    float4 position : SV_Position;
    float4 color : COLOR;
    float2 tex : TEXCOORD0;
};

VSOut VSMain(VSIn input) {
    VSOut output;
    output.position = float4(input.position, 0.0, 1.0);
    output.color = input.color;
    return output;
}

[maxvertexcount(8)]
void GSMain(point VSOut input[1], uint primitive : SV_PrimitiveID, inout TriangleStream<GSOut> stream) {
    if (input[0].color.a < 0.5) {
        return;
    }
    const float2 corners[4] = {float2(-1, 1), float2(1, 1), float2(-1, -1), float2(1, -1)};
    const float2 texels[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};
    GSOut output;
    for (int i = 0; i < 4; ++i) {
        output.position = input[0].position + float4(corners[i] * size, 0.0, 0.0);
        output.color = input[0].color;
        output.tex = texels[i];
        stream.Append(output);
    }
    stream.RestartStrip();
    if ((primitive & 1) != 0) {
        for (int j = 0; j < 4; ++j) {
            output.position = input[0].position + float4(corners[j] * size * 0.4, 0.0, 0.0);
            output.color = float4(1.0 - input[0].color.rgb, 1.0);
            output.tex = texels[j];
            stream.Append(output);
        }
        stream.RestartStrip();
    }
}

float4 PSMain(GSOut input) : SV_Target {
    const float edge = 1.0 - 0.9 * length(input.tex - 0.5);
    return float4(input.color.rgb * edge, 1.0);
}
