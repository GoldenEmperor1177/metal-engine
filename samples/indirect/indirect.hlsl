// CSArgs writes the arguments of a later dispatch and a draw count. CSWork is that dispatch.
// The vertex shader reports whether SV_VertexID and SV_InstanceID start at zero, as D3D12 says they
// do whatever the start locations of the draw are.
RWStructuredBuffer<uint> Arguments : register(u0);
RWStructuredBuffer<uint> Output : register(u1);

[numthreads(1, 1, 1)]
void CSArgs() {
    Arguments[0] = 4; // thread groups
    Arguments[1] = 1;
    Arguments[2] = 1;
    Arguments[3] = 2; // draws to run out of three
}

[numthreads(64, 1, 1)]
void CSWork(uint3 id : SV_DispatchThreadID) {
    Output[id.x] = id.x * 5 + 2;
}

struct Vertex {
    float2 position : POSITION;
    float shade : COLOR;
};
struct Varying {
    float4 position : SV_Position;
    float3 color : COLOR;
};

Varying VSMain(Vertex v, uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    Varying o;
    o.position = float4(v.position, 0.0, 1.0);
    o.color = float3(v.shade, vertex < 6 ? 1.0 : 0.0, instance == 0 ? 1.0 : 0.0);
    return o;
}

float4 PSMain(Varying i) : SV_Target {
    return float4(i.color, 1.0);
}
