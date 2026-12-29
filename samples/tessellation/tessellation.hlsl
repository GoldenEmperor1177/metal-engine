// Patches cut into small triangles. The vertex shader passes the control points on. A triangle
// patch gets as many segments on each edge and inside as the first constant says, the domain
// shader blends the control points with the barycentric coordinates it is given and bends the
// surface. A quad patch is cut with fractional spacing, by the second constant inside and the first
// on its edges, and passes a value of its own from the hull shader to the domain shader.
cbuffer Constants : register(b0) {
    float g_factor;
    float g_inside;
    float g_bump;
    float g_unused;
};

struct ControlPoint {
    float3 position : POSITION;
    float3 color : COLOR;
};

struct TriFactors {
    float edges[3] : SV_TessFactor;
    float inside : SV_InsideTessFactor;
};

struct QuadFactors {
    float edges[4] : SV_TessFactor;
    float inside[2] : SV_InsideTessFactor;
    float bump : BUMP;
};

struct DomainOutput {
    float4 position : SV_Position;
    float3 color : COLOR;
};

// A vertex has its position and color, and an instance an offset that moves all of its vertices.
struct VertexInput {
    float3 position : POSITION;
    float3 color : COLOR;
    float2 offset : OFFSET;
};

ControlPoint VSMain(VertexInput input) {
    ControlPoint output;
    output.position = input.position + float3(input.offset, 0.0);
    output.color = input.color;
    return output;
}

TriFactors TriFactorsMain(InputPatch<ControlPoint, 3> patch) {
    TriFactors f;
    f.edges[0] = g_factor;
    f.edges[1] = g_factor;
    f.edges[2] = g_factor;
    f.inside = g_factor;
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

[domain("tri")]
DomainOutput DSMain(TriFactors factors, float3 weights : SV_DomainLocation,
                    const OutputPatch<ControlPoint, 3> patch) {
    DomainOutput o;
    const float3 p = weights.x * patch[0].position + weights.y * patch[1].position +
                     weights.z * patch[2].position;
    // Bend the surface, so that how finely it is cut shows in its outline.
    o.position = float4(p.x, p.y + 0.08 * sin(weights.x * 9.0), p.z, 1.0);
    o.color = weights.x * patch[0].color + weights.y * patch[1].color + weights.z * patch[2].color;
    return o;
}

QuadFactors QuadFactorsMain(InputPatch<ControlPoint, 4> patch) {
    QuadFactors f;
    f.edges[0] = g_factor;
    f.edges[1] = g_factor;
    f.edges[2] = g_factor;
    f.edges[3] = g_factor;
    f.inside[0] = g_inside;
    f.inside[1] = g_inside;
    f.bump = g_bump;
    return f;
}

[domain("quad")]
[partitioning("fractional_even")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(4)]
[patchconstantfunc("QuadFactorsMain")]
ControlPoint HSQuad(InputPatch<ControlPoint, 4> patch, uint id : SV_OutputControlPointID) {
    return patch[id];
}

[domain("quad")]
DomainOutput DSQuad(QuadFactors factors, float2 uv : SV_DomainLocation,
                    const OutputPatch<ControlPoint, 4> patch) {
    DomainOutput o;
    const float3 bottom = lerp(patch[0].position, patch[1].position, uv.x);
    const float3 top = lerp(patch[3].position, patch[2].position, uv.x);
    const float3 p = lerp(bottom, top, uv.y);
    o.position = float4(p.x, p.y + factors.bump * sin(uv.x * 12.0), p.z, 1.0);
    const float3 low = lerp(patch[0].color, patch[1].color, uv.x);
    const float3 high = lerp(patch[3].color, patch[2].color, uv.x);
    o.color = lerp(low, high, uv.y);
    return o;
}

float4 PSMain(DomainOutput input) : SV_Target {
    return float4(input.color, 1.0);
}
