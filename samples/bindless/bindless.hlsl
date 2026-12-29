// Shader model 6.6 descriptor heap indexing: textures, structured and typed buffers and a sampler
// are picked out of the heaps by index, and so are a typed buffer and a texture that are written.
// A texture of one dimension and a volume are read too. The indices come from a constant buffer. The first pass writes; the second reads everything back
// into a buffer that is also taken from the heap.
cbuffer Indices : register(b0) {
    uint TextureIndex;
    uint OtherTextureIndex;
    uint BufferIndex;
    uint OutputIndex;
    uint SamplerIndex;
    uint FloatViewIndex;
    uint UintViewIndex;
    uint WrittenBufferIndex;
    uint WrittenTextureIndex;
    uint Pass;
    uint ConstantIndex;
    uint WrittenArrayIndex;
    uint LineIndex;
    uint VolumeIndex;
};

struct Scale {
    float4 value;
};

[numthreads(1, 1, 1)]
void CSMain() {
    RWBuffer<float> written_buffer = ResourceDescriptorHeap[WrittenBufferIndex];
    RWTexture2D<float> written_texture = ResourceDescriptorHeap[WrittenTextureIndex];
    RWTexture2DArray<float> written_array = ResourceDescriptorHeap[WrittenArrayIndex];
    if (Pass == 0) {
        written_buffer[1] = 7.5;
        written_texture[uint2(1, 2)] = 8.5;
        written_array[uint3(1, 2, 1)] = 9.5;
        return;
    }
    Buffer<float> floats = ResourceDescriptorHeap[FloatViewIndex];
    Buffer<uint> bits = ResourceDescriptorHeap[UintViewIndex];
    Texture2D<float4> texture = ResourceDescriptorHeap[TextureIndex];
    Texture2D<float4> other = ResourceDescriptorHeap[OtherTextureIndex];
    StructuredBuffer<float> source = ResourceDescriptorHeap[BufferIndex];
    RWStructuredBuffer<float> output = ResourceDescriptorHeap[OutputIndex];
    SamplerState linear_sampler = SamplerDescriptorHeap[SamplerIndex];

    const float4 a = texture.Load(int3(0, 0, 0));
    const float4 b = other.Load(int3(1, 1, 0));
    const float4 c = texture.SampleLevel(linear_sampler, float2(0.5, 0.5), 0);
    output[0] = a.r;
    output[1] = a.g;
    output[2] = b.b;
    output[3] = c.r;
    output[4] = source[1] + source[2];
    output[5] = float(BufferIndex);
    output[6] = floats[2];
    output[7] = written_buffer[1];
    output[8] = written_texture[uint2(1, 2)];
    output[9] = asfloat(bits[3]);
    ConstantBuffer<Scale> scale = ResourceDescriptorHeap[ConstantIndex];
    output[10] = scale.value.y;
    output[11] = written_array[uint3(1, 2, 1)];
    Texture1D<float> narrow = ResourceDescriptorHeap[LineIndex];
    Texture3D<float> volume = ResourceDescriptorHeap[VolumeIndex];
    output[12] = narrow.Load(int2(2, 0));
    output[13] = volume.Load(int4(1, 1, 1, 0));
}
