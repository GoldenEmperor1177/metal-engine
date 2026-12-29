// Mesh and amplification shaders that write unordered access views: the amplification shader a
// root view (u1), the mesh shader a root view (u0) and a view in a descriptor table (u2).
RWStructuredBuffer<uint> MeshLog : register(u0);
RWStructuredBuffer<uint> AmpLog : register(u1);
RWStructuredBuffer<uint> TableLog : register(u2);

struct Payload {
    uint value;
};
groupshared Payload payload;

struct Vertex {
    float4 position : SV_Position;
};

[numthreads(1, 1, 1)]
void ASMain() {
    InterlockedAdd(AmpLog[0], 1);
    AmpLog[1] = 7;
    payload.value = 5;
    DispatchMesh(2, 1, 1, payload);
}

[numthreads(1, 1, 1)]
[outputtopology("triangle")]
void MSMain(uint3 group : SV_GroupID, in payload Payload given, out vertices Vertex verts[3],
            out indices uint3 triangles[1]) {
    SetMeshOutputCounts(3, 1);
    InterlockedAdd(MeshLog[0], 1);
    MeshLog[1 + group.x] = 100 + group.x + given.value;
    TableLog[group.x] = 200 + group.x;
    verts[0].position = float4(-1, -1, 0, 1);
    verts[1].position = float4(3, -1, 0, 1);
    verts[2].position = float4(-1, 3, 0, 1);
    triangles[0] = uint3(0, 1, 2);
}

float4 PSMain(Vertex input) : SV_Target {
    return float4(1, 0, 0, 1);
}
