RaytracingAccelerationStructure scene : register(t0);
RWStructuredBuffer<float4> output : register(u0);
struct Payload { float4 color; uint depth; };

[shader("raygeneration")]
void RayGen() {
    uint2 idx = DispatchRaysIndex().xy;
    RayDesc ray;
    ray.Origin = float3((float)idx.x + 0.5, 0.5, -1.0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0; ray.TMax = 100;
    Payload p; p.color = float4(0,0,0,0); p.depth = 0;
    TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 1, 0, ray, p);
    output[idx.x] = p.color;
}

[shader("miss")]
void Miss(inout Payload p) { p.color = float4(0, 0, 1, 1); }

[shader("closesthit")]
void Hit(inout Payload p, BuiltInTriangleIntersectionAttributes a) {
    p.color = float4(a.barycentrics, RayTCurrent(), (float)InstanceID());
}
