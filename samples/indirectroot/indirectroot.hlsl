// Commands that set root arguments before they dispatch or draw. A constant buffer view and root
// constants come from the command, and one constant of the block keeps the value the list gave it.
cbuffer Place : register(b0) {
    float2 area; // the strip a draw covers, in clip space from top to bottom
    uint seed;
};
cbuffer Values : register(b1) {
    uint base;
    uint add;
    uint index;
};
RWStructuredBuffer<uint> Output : register(u0);

[numthreads(1, 1, 1)]
void CSRoot() {
    Output[index] = base + seed * 1000 + add;
}

static const float2 kCorner[6] = {float2(0, 0), float2(1, 0), float2(0, 1),
                                  float2(0, 1), float2(1, 0), float2(1, 1)};

float4 VSRoot(uint vertex : SV_VertexID) : SV_Position {
    const float2 corner = kCorner[vertex];
    return float4(corner.x * 2.0 - 1.0, lerp(area.x, area.y, corner.y), 0.0, 1.0);
}

// The constants of a draw: red and green; blue is fixed.
float4 PSRoot() : SV_Target {
    return float4(base / 255.0, add / 255.0, 128.0 / 255.0, 1.0);
}
