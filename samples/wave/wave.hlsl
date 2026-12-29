// Wave and quad operations: sums, prefixes, broadcasts, votes and quad reads across 64 threads.
RWStructuredBuffer<uint> Output : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x;
    const uint base = i * 12;
    Output[base + 0] = WaveGetLaneIndex();
    Output[base + 1] = WaveGetLaneCount();
    Output[base + 2] = WaveActiveSum(i);
    Output[base + 3] = WavePrefixSum(i);
    Output[base + 4] = WaveReadLaneFirst(i);
    Output[base + 5] = countbits(WaveActiveBallot(true).x);
    Output[base + 6] = WaveActiveAllTrue(i < 1000) ? 1u : 0u;
    Output[base + 7] = WaveActiveAnyTrue(i == 5) ? 1u : 0u;
    Output[base + 8] = WaveActiveMax(i);
    Output[base + 9] = QuadReadAcrossX(i);
    Output[base + 10] = QuadReadAcrossY(i);
    Output[base + 11] = WaveActiveCountBits(i % 3 == 0);
}
