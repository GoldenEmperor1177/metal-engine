// Draws flat and sloped quads into two depth textures, one rasterizer state each, and reads the
// stored depths back.
cbuffer Quad : register(b0) {
    float Left;  // depth at the left edge
    float Right; // and at the right one
};

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float x = (id & 1) != 0 ? 1.0 : -1.0;
    const float y = (id & 2) != 0 ? -1.0 : 1.0;
    return float4(x, y, (id & 1) != 0 ? Right : Left, 1.0);
}

Texture2D<float> Depth32 : register(t0);
Texture2D<float> Depth16 : register(t1);
RWStructuredBuffer<float> Output : register(u0);

// The quads are side by side, 64 texels apart; one value from the middle of each.
[numthreads(7, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const int3 at = int3(id.x * 64 + 32, 32, 0);
    Output[id.x] = Depth32.Load(at);
    Output[7 + id.x] = Depth16.Load(at);
}
