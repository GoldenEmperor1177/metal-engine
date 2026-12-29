// A ray tracing pipeline: DispatchRays starts one ray generation shader for each cell of a grid
// of eleven by two. Each traces one ray into a scene of four instances, which use four hit groups,
// with two miss shaders; one of the hits traces a second ray, one group has an any-hit shader that
// ignores one of the two triangles, one is a sphere made by an intersection shader, and one cell
// calls a callable shader instead.
RaytracingAccelerationStructure scene : register(t0);
RWStructuredBuffer<float4> results : register(u0);

struct Payload {
    float4 data;
    uint depth;
    float local;
};

// What the shader tables hand to two of the shaders: constants, a buffer and a counter, in a local
// root signature.
cbuffer LocalConstants : register(b1) {
    float local_scale;
    uint local_extra;
};
ByteAddressBuffer local_data : register(t1);
RWStructuredBuffer<uint> local_counter : register(u1);
// A descriptor table in the same local root signature: two buffers to read and one to write.
ByteAddressBuffer table_data[2] : register(t2);
RWByteAddressBuffer table_out : register(u2);

struct SphereAttributes {
    float3 normal;
};

struct CallData {
    float4 value;
};

[shader("raygeneration")]
void RayGen() {
    const uint2 cell = DispatchRaysIndex().xy;
    const uint x = cell.x;
    RayDesc ray;
    ray.Origin = float3(0.25, 0.25, -1.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.0;
    ray.TMax = 100.0;
    uint flags = RAY_FLAG_NONE;
    uint mask = 0xff;
    Payload payload;
    payload.data = float4(5, 5, 5, 5);
    payload.depth = 0;
    payload.local = -9.0;
    if (x == 1) {
        ray.Origin = float3(2.25, 0.25, -1.0); // the second instance
    } else if (x == 2) {
        ray.Origin = float3(5.0, 5.0, -1.0); // beside everything
    } else if (x == 3) {
        flags = RAY_FLAG_SKIP_CLOSEST_HIT_SHADER;
    } else if (x == 4) {
        mask = 0; // no instance has this mask
    } else if (x == 5) {
        payload.depth = 1; // asks the hit shader to trace again
    } else if (x == 6) {
        ray.Origin = float3(4.25, 0.25, -1.0); // the first triangle of a square with an any-hit shader
    } else if (x == 7) {
        ray.Origin = float3(4.75, 0.75, -1.0); // the second
    } else if (x == 8) {
        ray.Origin = float3(8.5, 0.5, -1.0); // a sphere
    } else if (x == 9) {
        ray.Origin = float3(8.1, 0.1, -1.0); // in the box of the sphere, but not in it
    }
    if (x == 10) {
        CallData call;
        call.value = float4(1, 2, 3, 4);
        CallShader(0, call);
        payload.data = call.value;
        payload.depth = 77;
    } else {
        TraceRay(scene, flags, mask, 0, 1, cell.y, ray, payload);
    }
    const uint index = (cell.y * DispatchRaysDimensions().x + x) * 2;
    results[index] = payload.data;
    results[index + 1] = float4(payload.depth, DispatchRaysDimensions().x, DispatchRaysIndex().y, payload.local);
}

[shader("miss")]
void Miss0(inout Payload payload) {
    payload.data = float4(-1, 0, 0, 0);
    payload.depth += 1;
}

[shader("miss")]
void Miss1(inout Payload payload) {
    payload.local = local_scale;
    payload.data = float4(-2, 0, 0, 0);
    payload.depth += 1;
}

[shader("closesthit")]
void HitA(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes) {
    float other = attributes.barycentrics.x;
    if (payload.depth == 1) {
        RayDesc ray;
        ray.Origin = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
        ray.Direction = float3(0.0, 0.0, -1.0);
        ray.TMin = 0.001;
        ray.TMax = 100.0;
        Payload second;
        second.data = float4(0, 0, 0, 0);
        second.depth = 100;
        second.local = 0;
        TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 1, 0, ray, second);
        other = second.depth;
    }
    payload.data = float4(1, RayTCurrent(), InstanceID(), other);
    payload.depth = 1000 + PrimitiveIndex();
    payload.local = local_scale * asfloat(local_data.Load(4)) + float(local_extra) +
                    asfloat(table_data[1].Load(0));
    table_out.Store(0, 77);
    uint before;
    InterlockedAdd(local_counter[0], local_extra, before);
}

[shader("closesthit")]
void HitB(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes) {
    payload.data = float4(2, RayTCurrent(), InstanceID(), attributes.barycentrics.y);
    payload.depth = 2000 + PrimitiveIndex();
}

[shader("anyhit")]
void AnyAlpha(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes) {
    payload.depth += 10;
    if (PrimitiveIndex() == 0) {
        IgnoreHit();
    }
}

[shader("closesthit")]
void HitC(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes) {
    payload.data = float4(3, RayTCurrent(), InstanceID(), attributes.barycentrics.x);
    payload.depth = 3000 + PrimitiveIndex() + payload.depth;
}

[shader("intersection")]
void SphereIntersect() {
    const float3 o = ObjectRayOrigin() - float3(0.5, 0.5, 0.5);
    const float3 d = ObjectRayDirection();
    const float b = dot(o, d);
    const float c = dot(o, o) - 0.25;
    const float discriminant = b * b - c;
    if (discriminant >= 0.0) {
        const float t = -b - sqrt(discriminant);
        SphereAttributes attributes;
        attributes.normal = normalize(o + d * t);
        ReportHit(t, 7, attributes);
    }
}

[shader("closesthit")]
void HitD(inout Payload payload, SphereAttributes attributes) {
    payload.data = float4(4, RayTCurrent(), InstanceID(), attributes.normal.z);
    payload.depth = 4000 + HitKind();
}

[shader("callable")]
void Callable0(inout CallData data) {
    data.value = data.value * 2 + float4(0, 0, 0, 100);
}

// Root signatures the library carries itself: the global one, and the local one of the first hit
// group and the second miss shader.
GlobalRootSignature GlobalRoot = {"RootFlags(0), SRV(t0), UAV(u0)"};
LocalRootSignature LocalRoot = {
    "RootFlags(LOCAL_ROOT_SIGNATURE), RootConstants(num32BitConstants = 2, b1), SRV(t1), UAV(u1), "
    "DescriptorTable(SRV(t2, numDescriptors = 2), UAV(u2))"};
SubobjectToExportsAssociation LocalAssociation = {"LocalRoot", "HitGroupA;Miss1"};
