// A triangle over the whole viewport, in one color; the instance picks the viewport.
cbuffer Color : register(b0) {
    float4 Tint;
};

struct Vertex {
    float4 position : SV_Position;
    uint viewport : SV_ViewportArrayIndex;
};

Vertex VSMain(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    Vertex v;
    v.position = float4((id & 1) != 0 ? 3.0 : -1.0, (id & 2) != 0 ? 3.0 : -1.0, 0.5, 1.0);
    v.viewport = instance;
    return v;
}

float4 PSMain() : SV_Target {
    return Tint;
}
