// Stream output from a domain shader. A triangle patch and a quad patch are cut by the
// tessellator and the domain shader's outputs are written to a buffer, three vertices for every
// triangle the tessellator made. The domain shader gives out the domain location itself, so the
// program can check that every position is what the location says and that the triangles cover the
// patch once. A quad domain shader reads the tessellation factors; a set of isolines is cut into
// lines and drawn too; a triangle patch with point output streams out its points.
struct ControlPoint {
    float3 position : POSITION;
};

// Two triangle patches, one after the other; the second is moved to the right.
ControlPoint VSMain(uint id : SV_VertexID) {
    static const float2 kTriangle[3] = {float2(0.0, 0.0), float2(0.5, 0.0), float2(0.25, 0.5)};
    ControlPoint output;
    const uint patch = id / 3;
    const uint corner = id % 3;
    output.position = float3(kTriangle[corner] + float2(float(patch), 0.0), 0.0);
    return output;
}

// Two quad patches.
ControlPoint VSQuad(uint id : SV_VertexID) {
    static const float2 kQuad[4] = {float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 0.5),
                                    float2(0.0, 0.5)};
    ControlPoint output;
    const uint patch = id / 4;
    output.position = float3(kQuad[id % 4] + float2(2.0 * float(patch), 0.0), 0.0);
    return output;
}

struct TriFactors {
    float edges[3] : SV_TessFactor;
    float inside : SV_InsideTessFactor;
};

struct QuadFactors {
    float edges[4] : SV_TessFactor;
    float inside[2] : SV_InsideTessFactor;
    float scale : SCALE;
};

TriFactors TriFactorsMain(InputPatch<ControlPoint, 3> patch) {
    TriFactors f;
    f.edges[0] = 3.0;
    f.edges[1] = 3.0;
    f.edges[2] = 3.0;
    f.inside = 3.0;
    return f;
}

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("TriFactorsMain")]
ControlPoint HSMain(InputPatch<ControlPoint, 3> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

// Different factors on every edge and inside, and a value the hull shader makes for the patch.
QuadFactors QuadFactorsMain(InputPatch<ControlPoint, 4> patch) {
    QuadFactors f;
    f.edges[0] = 2.0;
    f.edges[1] = 3.0;
    f.edges[2] = 4.0;
    f.edges[3] = 5.0;
    f.inside[0] = 4.0;
    f.inside[1] = 2.0;
    f.scale = 2.0;
    return f;
}

[domain("quad")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(4)]
[patchconstantfunc("QuadFactorsMain")]
ControlPoint HSQuad(InputPatch<ControlPoint, 4> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

// The location and the patch value share a register: tessellation stages cannot split one.
struct DomainOutput {
    float4 position : SV_Position;
    float4 location_scale : TEXCOORD0;
    uint patch : TEXCOORD1;
};

[domain("tri")]
DomainOutput DSMain(TriFactors factors, float3 weights : SV_DomainLocation, uint id : SV_PrimitiveID,
                    const OutputPatch<ControlPoint, 3> patch) {
    DomainOutput o;
    const float3 p = weights.x * patch[0].position + weights.y * patch[1].position +
                     weights.z * patch[2].position;
    o.position = float4(p.xy * 0.5 - float2(0.75, 0.0), 0.0, 1.0);
    o.location_scale = float4(weights, 1.0);
    o.patch = id;
    return o;
}

[domain("quad")]
DomainOutput DSQuad(QuadFactors factors, float2 uv : SV_DomainLocation, uint id : SV_PrimitiveID,
                    const OutputPatch<ControlPoint, 4> patch) {
    DomainOutput o;
    const float3 bottom = lerp(patch[0].position, patch[1].position, uv.x);
    const float3 top = lerp(patch[3].position, patch[2].position, uv.x);
    const float3 p = lerp(bottom, top, uv.y);
    o.position = float4(p.xy * 0.25 - float2(0.75, 0.0), 0.0, 1.0);
    o.location_scale = float4(uv, 0.0, factors.scale + 100.0 * factors.edges[2]);
    o.patch = id;
    return o;
}

float4 PSMain(DomainOutput input) : SV_Target {
    return float4(1.0, 1.0, 1.0, 1.0);
}

// Triangle patches that make points.
TriFactors PointFactorsMain(InputPatch<ControlPoint, 3> patch);
[domain("tri")]
[partitioning("integer")]
[outputtopology("point")]
[outputcontrolpoints(3)]
[patchconstantfunc("PointFactorsMain")]
ControlPoint HSPoint(InputPatch<ControlPoint, 3> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

TriFactors PointFactorsMain(InputPatch<ControlPoint, 3> patch) {
    TriFactors f;
    f.edges[0] = 2.0;
    f.edges[1] = 2.0;
    f.edges[2] = 2.0;
    f.inside = 2.0;
    return f;
}

// Two patches of isolines: three lines, each of four segments, between two control points.
ControlPoint VSIso(uint id : SV_VertexID) {
    ControlPoint output;
    output.position = float3(float(id % 2) + 2.0 * float(id / 2), 0.0, 0.0);
    return output;
}

struct IsoFactors {
    float edges[2] : SV_TessFactor;
};

IsoFactors IsoFactorsMain(InputPatch<ControlPoint, 2> patch) {
    IsoFactors f;
    f.edges[0] = 3.0;
    f.edges[1] = 4.0;
    return f;
}

[domain("isoline")]
[partitioning("integer")]
[outputtopology("line")]
[outputcontrolpoints(2)]
[patchconstantfunc("IsoFactorsMain")]
ControlPoint HSIso(InputPatch<ControlPoint, 2> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

[domain("isoline")]
DomainOutput DSIso(IsoFactors factors, float2 uv : SV_DomainLocation, uint id : SV_PrimitiveID,
                   const OutputPatch<ControlPoint, 2> patch) {
    DomainOutput o;
    const float3 p = lerp(patch[0].position, patch[1].position, uv.x);
    o.position = float4(p.x * 0.5 - 0.75, p.y + uv.y * 0.4, 0.0, 1.0);
    o.location_scale = float4(uv, 0.0, 1.0);
    o.patch = id;
    return o;
}

// Triangle patches whose control points carry SV_Position, which the domain shader reads.
struct PositionPoint {
    float4 position : SV_Position;
};

PositionPoint VSPos(uint id : SV_VertexID) {
    static const float2 kTriangle[3] = {float2(0.0, 0.0), float2(0.5, 0.0), float2(0.25, 0.5)};
    PositionPoint output;
    output.position = float4(kTriangle[id % 3] + float2(float(id / 3), 0.0), 0.0, 1.0);
    return output;
}

TriFactors PositionFactorsMain(InputPatch<PositionPoint, 3> patch) {
    TriFactors f;
    f.edges[0] = 3.0;
    f.edges[1] = 3.0;
    f.edges[2] = 3.0;
    f.inside = 3.0;
    return f;
}

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("PositionFactorsMain")]
PositionPoint HSPos(InputPatch<PositionPoint, 3> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

[domain("tri")]
DomainOutput DSPos(TriFactors factors, float3 weights : SV_DomainLocation, uint id : SV_PrimitiveID,
                   const OutputPatch<PositionPoint, 3> patch) {
    DomainOutput o;
    const float4 p = weights.x * patch[0].position + weights.y * patch[1].position +
                     weights.z * patch[2].position;
    o.position = float4(p.xy * 0.5 - float2(0.75, 0.0), 0.0, 1.0);
    o.location_scale = float4(weights, 1.0);
    o.patch = id;
    return o;
}
