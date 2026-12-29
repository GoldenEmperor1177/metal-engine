// Inline ray tracing: one ray per thread against an acceleration structure the program built, with
// the results written for the program to check. The scene is a unit square of two triangles at z = 0
// and a copy of it moved two to the right and one back, and the rays go along +z from z = -1. A box
// for the shader to intersect itself sits at x from 4 to 5.
RaytracingAccelerationStructure scene : register(t0);
RWStructuredBuffer<float4> results : register(u0);

[numthreads(9, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    // Nine rays at (x, y).
    static const float2 kOrigins[9] = {
        float2(0.25, 0.25), float2(0.75, 0.75), float2(0.1, 0.6), float2(2.25, 0.25),
        float2(2.75, 0.75), float2(1.5, 0.5),   float2(5.0, 5.0), float2(-0.5, 0.5), float2(4.5, 0.5)};
    RayDesc ray;
    ray.Origin = float3(kOrigins[id.x], -1.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.0;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
    while (query.Proceed()) {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            query.CommitNonOpaqueTriangleHit();
        } else if (query.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            // The box is the program's to intersect: the ray enters it at z = 0, which is t = 1.
            query.CommitProceduralPrimitiveHit(1.0);
        }
    }
    float4 first = float4(0, 0, 0, 0);
    float4 second = float4(0, 0, 0, 0);
    if (query.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT) {
        first = float4(2.0, query.CommittedRayT(), (float)query.CommittedInstanceID(),
                       (float)query.CommittedPrimitiveIndex());
        second = float4(0.0, 0.0, (float)query.CommittedInstanceIndex(),
                        (float)query.CommittedGeometryIndex());
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        const float2 bary = query.CommittedTriangleBarycentrics();
        first = float4(1.0, query.CommittedRayT(), (float)query.CommittedInstanceID(),
                       (float)query.CommittedPrimitiveIndex());
        second = float4(bary.x, bary.y, (float)query.CommittedInstanceIndex(),
                        (float)query.CommittedGeometryIndex());
    }
    results[id.x * 2] = first;
    results[id.x * 2 + 1] = second;
}
