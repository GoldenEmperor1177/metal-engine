// A pixel shader that writes fewer components than its targets have.
struct Outputs {
    float3 color : SV_Target0;
    float mask : SV_Target1;
};

Outputs PSMain(float4 position : SV_Position) {
    Outputs o;
    o.color = position.xyz;
    o.mask = position.w;
    return o;
}
