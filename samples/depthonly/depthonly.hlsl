// A rectangle from the left edge to `right`, at one depth.
cbuffer Params : register(b0) {
    float right;
    float depth;
};

float4 VSMain(uint vertex : SV_VertexID) : SV_Position {
    const bool far_x = vertex == 2 || vertex == 4 || vertex == 5;
    const bool top = vertex == 1 || vertex == 3 || vertex == 4;
    return float4(far_x ? right : -1.0, top ? 1.0 : -1.0, depth, 1.0);
}

float4 PSMain() : SV_Target {
    return float4(0.0, 1.0, 0.0, 1.0);
}
