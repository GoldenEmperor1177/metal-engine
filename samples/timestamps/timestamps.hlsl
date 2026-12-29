// CSSpin: every thread does as many rounds of arithmetic as the root constant says, so how long a
// dispatch takes can be chosen and checked against the timestamps around it.
cbuffer Rounds : register(b0) { uint rounds; };
RWStructuredBuffer<float> Out : register(u0);

[numthreads(64, 1, 1)]
void CSSpin(uint3 id : SV_DispatchThreadID) {
    float v = id.x;
    for (uint i = 0; i < rounds; ++i) {
        v = frac(v * 1.31f + 0.7f);
    }
    Out[id.x] = v;
}
