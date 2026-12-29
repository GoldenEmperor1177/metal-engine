// Interlocked operations from 256 threads on a raw buffer and on group shared memory.
RWByteAddressBuffer Output : register(u0);
groupshared uint Shared[4];

[numthreads(256, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID, uint group_index : SV_GroupIndex) {
    const uint i = id.x;
    if (group_index < 4) {
        Shared[group_index] = group_index == 2 ? 0xFFFFFFFFu : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint original;
    Output.InterlockedAdd(0, 1, original);       // a counter
    Output.Store(64 + i * 4, original);          // what each thread was handed, to see them all
    Output.InterlockedAdd(4, original);          // the sum of what each thread saw: unique values
    Output.InterlockedMax(8, i);                 // the largest index
    uint before_min;
    Output.InterlockedMin(12, i, before_min);    // the smallest, starting from 0xFFFFFFFF
    Output.InterlockedOr(16, 1u << (i % 32));    // every bit
    Output.InterlockedAnd(20, ~(1u << (i % 32)));// every bit cleared
    Output.InterlockedXor(24, i);                // the xor of all indices
    uint previous;
    Output.InterlockedExchange(28, i, previous); // some index ends up here
    // A counter built from compare and exchange.
    uint seen = Output.Load(32);
    for (uint tries = 0; tries < 100000; ++tries) {
        uint was;
        Output.InterlockedCompareExchange(32, seen, seen + 1, was);
        if (was == seen) {
            break;
        }
        seen = was;
    }
    // The same on group shared memory.
    InterlockedAdd(Shared[0], 1);
    InterlockedMax(Shared[1], i);
    InterlockedMin(Shared[2], i);
    InterlockedXor(Shared[3], i);
    GroupMemoryBarrierWithGroupSync();
    if (group_index == 0) {
        Output.Store(36, Shared[0]);
        Output.Store(40, Shared[1]);
        Output.Store(44, Shared[2]);
        Output.Store(48, Shared[3]);
    }
}
