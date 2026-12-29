// A geometry shader with three output streams, each a list of points, written to three buffers by
// stream output: stream 0 takes a position and a pair of values, stream 1 two vectors for every
// input point, stream 2 one pair.
struct VSOut {
    float4 position : SV_Position;
    float2 value : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut output;
    output.position = float4((float)id, (float)id + 0.5, 0.25, 1.0);
    output.value = float2((float)id, 10.0 * (float)id);
    return output;
}

struct Second {
    float4 other : TEXCOORD1;
};

struct Third {
    float2 pair : TEXCOORD2;
};

[maxvertexcount(4)]
void GSMain(point VSOut input[1], inout PointStream<VSOut> first, inout PointStream<Second> second,
            inout PointStream<Third> third) {
    first.Append(input[0]);
    Second a;
    a.other = float4(input[0].value.x, 1, 0, 0);
    second.Append(a);
    a.other = float4(input[0].value.x, 2, 0, 0);
    second.Append(a);
    Third t;
    t.pair = float2(2.0 * input[0].value.x, 7);
    third.Append(t);
}
