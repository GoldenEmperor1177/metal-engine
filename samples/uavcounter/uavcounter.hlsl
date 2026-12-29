// CSFill: every thread takes a slot with IncrementCounter and writes its own number there.
// CSDrain: threads take values back off the end with DecrementCounter and record them.
RWStructuredBuffer<uint> Values : register(u0);
RWStructuredBuffer<uint> Taken : register(u1);

[numthreads(64, 1, 1)]
void CSFill(uint3 id : SV_DispatchThreadID) {
    const uint slot = Values.IncrementCounter();
    Values[slot] = id.x * 3 + 1;
}

[numthreads(64, 1, 1)]
void CSDrain(uint3 id : SV_DispatchThreadID) {
    const uint slot = Values.DecrementCounter();
    Taken[id.x] = Values[slot];
}
