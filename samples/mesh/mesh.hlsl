// A mesh shader makes a grid of quads with no vertex buffer: each thread of a group writes one
// quad, coloured by vertex from a buffer and darkened by a value given per primitive.
cbuffer Grid : register(b0) {
    float Scale;
};
StructuredBuffer<float4> Colors : register(t0);

struct Vertex {
    float4 position : SV_Position;
    float4 color : COLOR;
};
struct Primitive {
    nointerpolation float shade : SHADE;
};

[numthreads(4, 1, 1)]
[outputtopology("triangle")]
void MSMain(uint thread : SV_GroupIndex, uint3 group : SV_GroupID, out vertices Vertex verts[16],
            out indices uint3 triangles[8], out primitives Primitive prims[8]) {
    SetMeshOutputCounts(16, 8);
    const float2 cell = float2(group.x * 4 + thread, group.y);
    for (uint corner = 0; corner < 4; ++corner) {
        const float2 at = cell + float2(corner & 1, corner >> 1) * Scale;
        Vertex v;
        v.position = float4(at.x / 8.0 - 1.0, 1.0 - at.y / 2.0, 0, 1);
        v.color = Colors[(group.x + group.y * 4 + corner) % 8];
        verts[thread * 4 + corner] = v;
    }
    const uint first = thread * 4;
    triangles[thread * 2] = uint3(first, first + 1, first + 2);
    triangles[thread * 2 + 1] = uint3(first + 2, first + 1, first + 3);
    prims[thread * 2].shade = 1.0;
    prims[thread * 2 + 1].shade = 0.5;
}

float4 PSMain(Vertex input, Primitive primitive) : SV_Target {
    return float4(input.color.rgb * primitive.shade, 1);
}

// The same grid, lower down, started by an amplification shader that passes on which row to begin
// at. It reads a constant of its own, visible to that stage only.
cbuffer Start : register(b1) {
    uint FirstRow;
};
struct Payload {
    uint row;
};
groupshared Payload payload;

[numthreads(1, 1, 1)]
void ASMain() {
    payload.row = FirstRow;
    DispatchMesh(4, 2, 1, payload);
}

[numthreads(4, 1, 1)]
[outputtopology("triangle")]
void MSBelow(uint thread : SV_GroupIndex, uint3 group : SV_GroupID, in payload Payload given,
             out vertices Vertex verts[16], out indices uint3 triangles[8],
             out primitives Primitive prims[8]) {
    SetMeshOutputCounts(16, 8);
    const float2 cell = float2(group.x * 4 + thread, group.y + given.row);
    for (uint corner = 0; corner < 4; ++corner) {
        const float2 at = cell + float2(corner & 1, corner >> 1) * Scale;
        Vertex v;
        v.position = float4(at.x / 8.0 - 1.0, 1.0 - at.y / 2.0, 0, 1);
        v.color = Colors[(group.x + group.y * 4 + corner + 3) % 8];
        verts[thread * 4 + corner] = v;
    }
    const uint first = thread * 4;
    triangles[thread * 2] = uint3(first, first + 1, first + 2);
    triangles[thread * 2 + 1] = uint3(first + 2, first + 1, first + 3);
    prims[thread * 2].shade = 0.75;
    prims[thread * 2 + 1].shade = 1.0;
}
