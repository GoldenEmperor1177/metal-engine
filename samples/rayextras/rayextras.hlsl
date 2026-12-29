// More inline ray tracing: the same four rays traced from a compute shader and from a pixel shader.
// The scene is a unit square of two triangles, and a copy of it that the geometry's own transform
// moves up by three. A ray is the result of its index: status, distance, instance id, primitive.
RaytracingAccelerationStructure scene : register(t0);
RWStructuredBuffer<float4> results : register(u0);

float4 Trace(uint index) {
    static const float2 kOrigins[4] = {float2(0.25, 0.25), float2(0.75, 0.75), float2(0.25, 3.25),
                                       float2(5.0, 5.0)};
    RayDesc ray;
    ray.Origin = float3(kOrigins[index], -1.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.0;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
    while (query.Proceed()) {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        return float4(1.0, query.CommittedRayT(), (float)query.CommittedInstanceID(),
                      (float)query.CommittedPrimitiveIndex());
    }
    return float4(0, 0, 0, 0);
}

[numthreads(4, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    results[id.x] = Trace(id.x);
}

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 corner = float2((id << 1) & 2, id & 2);
    return float4(corner * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position) : SV_Target {
    const uint index = (uint)position.x;
    return index < 4 ? Trace(index) : float4(0, 0, 0, 0);
}
