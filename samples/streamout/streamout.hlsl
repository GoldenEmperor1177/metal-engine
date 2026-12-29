// Stream output: the vertex shader's outputs are written to buffers instead of being drawn. The
// position and color go to the first buffer and a pair of values the shader makes up to the second.
struct VSIn {
    float3 position : POSITION;
    float4 color : COLOR;
};

struct VSOut {
    float4 position : SV_Position;
    float4 color : COLOR;
    float2 tex : TEXCOORD0;
};

VSOut VSMain(VSIn input, uint id : SV_VertexID) {
    VSOut output;
    output.position = float4(input.position, 1.0);
    output.color = input.color * 0.5;
    output.tex = float2((float)id, (float)id * 10.0);
    return output;
}

// A point becomes a strip of four vertices, a square a quarter across, so each point makes two
// triangles. The texture coordinate says which corner each vertex is.
[maxvertexcount(4)]
void GSMain(point VSOut input[1], inout TriangleStream<VSOut> stream) {
    for (int i = 0; i < 4; ++i) {
        VSOut output = input[0];
        output.position.x += (float)(i & 1) * 0.25;
        output.position.y += (float)(i >> 1) * 0.25;
        output.tex.y = input[0].tex.y + (float)i;
        stream.Append(output);
    }
}

float4 PSMain(VSOut input) : SV_Target {
    return input.color;
}
