// Structured buffers read through registers well above the six Metal slots they share.
StructuredBuffer<uint> Low : register(t0);
StructuredBuffer<uint> Six : register(t6);
StructuredBuffer<uint> Fourteen : register(t14);
StructuredBuffer<uint> Twenty : register(t20);
RWStructuredBuffer<uint> Output : register(u0);

[numthreads(64, 1, 1)]
void CSHigh(uint3 id : SV_DispatchThreadID) {
    Output[id.x] = Six[id.x] + 100 * Fourteen[id.x] + 10000 * Twenty[id.x];
}

// t20 is in another Metal slot here than in CSHigh.
[numthreads(64, 1, 1)]
void CSLow(uint3 id : SV_DispatchThreadID) {
    Output[id.x] = Low[id.x] + 100 * Twenty[id.x];
}

StructuredBuffer<float4> Colors : register(t14);
StructuredBuffer<float2> Corners : register(t20);

float4 VSMain(uint vertex : SV_VertexID) : SV_Position {
    return float4(Corners[vertex], 0.0, 1.0);
}

float4 PSMain() : SV_Target {
    return Colors[1];
}
