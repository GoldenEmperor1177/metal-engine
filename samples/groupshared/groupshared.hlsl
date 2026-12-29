// A group-shared array of integers that is also written with floats, as blur shaders do. DXC
// writes the floats through a pointer cast to the same memory.
RWStructuredBuffer<uint> Output : register(u0);

groupshared uint Cache[64];

[numthreads(64, 1, 1)]
void CSMain(uint3 group : SV_GroupID, uint index : SV_GroupIndex) {
    const uint value = group.x * 64 + index;
    Cache[index] = f32tof16((float)index) | f32tof16((float)(index + 1)) << 16;
    GroupMemoryBarrierWithGroupSync();
    const uint packed = Cache[63 - index];
    const float sum = f16tof32(packed) + f16tof32(packed >> 16) + (float)value * 0.5;
    GroupMemoryBarrierWithGroupSync();
    Cache[index] = asuint(sum);
    GroupMemoryBarrierWithGroupSync();
    Output[value] = (uint)(asfloat(Cache[index ^ 1]) * 2.0);
}
