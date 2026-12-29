// Geometry shader instancing and adjacency, streamed out to a buffer. A vertex is (id, 0, 0, 1).
// GSInst runs twice for every point and writes what instance and primitive it is. GSAdj takes
// lines with adjacency, four vertices, and writes their ids in order.
struct VSOut {
    float4 position : SV_Position;
};

struct GSOut {
    float4 position : SV_Position;
    float4 info : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    o.position = float4(float(id), 0.0, 0.0, 1.0);
    return o;
}

[instance(2)] [maxvertexcount(1)] void GSInst(point VSOut input[1], uint instance : SV_GSInstanceID,
                                              uint primitive : SV_PrimitiveID,
                                              inout PointStream<GSOut> stream) {
    GSOut o;
    o.position = input[0].position;
    o.info = float4(input[0].position.x, float(instance), float(primitive), 0.0);
    stream.Append(o);
}

[maxvertexcount(1)] void GSAdj(lineadj VSOut input[4], inout PointStream<GSOut> stream) {
    GSOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    o.info = float4(input[0].position.x, input[1].position.x, input[2].position.x,
                    input[3].position.x);
    stream.Append(o);
}

// GSTriAdj takes triangles with adjacency, six vertices, and writes their ids in two records.
[maxvertexcount(2)] void GSTriAdj(triangleadj VSOut input[6], inout PointStream<GSOut> stream) {
    GSOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    o.info = float4(input[0].position.x, input[1].position.x, input[2].position.x,
                    input[3].position.x);
    stream.Append(o);
    o.info = float4(input[4].position.x, input[5].position.x, 0.0, 0.0);
    stream.Append(o);
}

// GSTex reads a texture with a sampler and with a load, from the geometry stage.
Texture2D<float> Tex : register(t0);
SamplerState Samp : register(s0);

[maxvertexcount(1)] void GSTex(point VSOut input[1], inout PointStream<GSOut> stream) {
    GSOut o;
    o.position = input[0].position;
    o.info = float4(Tex.SampleLevel(Samp, float2(0.75, 0.25), 0), Tex.Load(int3(1, 1, 0)),
                    input[0].position.x, 0.0);
    stream.Append(o);
}
