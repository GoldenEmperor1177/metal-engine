// Loads every texel through a typed UAV and stores a value that depends on what was loaded.
RWTexture2D<float4> Floats : register(u0);
RWTexture2D<uint4> Uints : register(u0);
RWTexture2D<int4> Sints : register(u0);

[numthreads(4, 4, 1)]
void CSFloat(uint3 id : SV_DispatchThreadID) {
    Floats[id.xy] = Floats[id.xy] * 2.0f;
}

[numthreads(4, 4, 1)]
void CSUint(uint3 id : SV_DispatchThreadID) {
    Uints[id.xy] = Uints[id.xy] * 2u + 1u;
}

[numthreads(4, 4, 1)]
void CSSint(uint3 id : SV_DispatchThreadID) {
    Sints[id.xy] = Sints[id.xy] * 2 + 1;
}

// Three components, as a renderer declares an R11G11B10 target.
RWTexture2D<float3> Colors : register(u0);
RWTexture2DArray<float3> Layers : register(u0);
RWBuffer<float3> Elements : register(u0);

[numthreads(4, 4, 1)]
void CSColor(uint3 id : SV_DispatchThreadID) {
    Colors[id.xy] = Colors[id.xy] * 2.0f;
}

// Moves each layer's texels to the other layer, doubled.
[numthreads(4, 4, 1)]
void CSLayers(uint3 id : SV_DispatchThreadID) {
    const float3 first = Layers[uint3(id.xy, 0)];
    const float3 second = Layers[uint3(id.xy, 1)];
    Layers[uint3(id.xy, 0)] = second * 2.0f;
    Layers[uint3(id.xy, 1)] = first * 2.0f;
}

[numthreads(16, 1, 1)]
void CSBuffer(uint3 id : SV_DispatchThreadID) {
    Elements[id.x] = Elements[id.x] * 2.0f;
}
