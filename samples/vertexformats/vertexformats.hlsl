// Passes one vertex attribute through to the pixel shader as four floats.
float4 corner(uint vertex) {
    return float4(vertex == 2 ? 3.0 : -1.0, vertex == 1 ? 3.0 : -1.0, 0.0, 1.0);
}

struct Passed {
    float4 position : SV_Position;
    nointerpolation float4 value : VALUE;
};

Passed VSFloat(float4 value : VALUE, uint vertex : SV_VertexID) {
    Passed o = {corner(vertex), value};
    return o;
}

Passed VSUint(uint4 value : VALUE, uint vertex : SV_VertexID) {
    Passed o = {corner(vertex), float4(value)};
    return o;
}

Passed VSSint(int4 value : VALUE, uint vertex : SV_VertexID) {
    Passed o = {corner(vertex), float4(value)};
    return o;
}

float4 PSMain(Passed input) : SV_Target {
    return input.value;
}
