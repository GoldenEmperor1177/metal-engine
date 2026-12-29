// Seven structured buffers: one more than there are Metal slots for them.
StructuredBuffer<uint> A : register(t0);
StructuredBuffer<uint> B : register(t1);
StructuredBuffer<uint> C : register(t2);
StructuredBuffer<uint> D : register(t3);
StructuredBuffer<uint> E : register(t4);
StructuredBuffer<uint> F : register(t5);
StructuredBuffer<uint> G : register(t6);
StructuredBuffer<uint> Far : register(t64);
RWStructuredBuffer<uint> Output : register(u0);

[numthreads(1, 1, 1)]
void CSSeven(uint3 id : SV_DispatchThreadID) {
    Output[0] = A[0] + B[0] + C[0] + D[0] + E[0] + F[0] + G[0];
}

[numthreads(1, 1, 1)]
void CSFar(uint3 id : SV_DispatchThreadID) {
    Output[0] = Far[0];
}
