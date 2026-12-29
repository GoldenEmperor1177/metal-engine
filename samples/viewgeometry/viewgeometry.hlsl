// View instancing with a geometry shader: one draw makes two views of a triangle the geometry
// shader copies. The vertex shader shifts the triangle by the view; the geometry shader colors it by
// SV_ViewID; the pipeline sends the first view to layer 0 and the second to layer 1.
struct VSOut {
    float4 position : SV_Position;
    uint view : VIEW;
};

struct GSOut {
    float4 position : SV_Position;
    float4 color : COLOR;
};

VSOut VSMain(uint id : SV_VertexID, uint view : SV_ViewID) {
    const float2 corner = float2((id << 1) & 2, id & 2);
    VSOut o;
    o.position = float4(corner * 2.0 - 1.0, 0.0, 1.0);
    o.view = view;
    return o;
}

[maxvertexcount(3)] void GSMain(triangle VSOut input[3], uint view : SV_ViewID,
                                inout TriangleStream<GSOut> stream) {
    for (int i = 0; i < 3; ++i) {
        GSOut o;
        o.position = input[i].position;
        // The vertex shader's view and the geometry shader's must agree.
        o.color = (view == 0 && input[i].view == 0) ? float4(1, 0, 0, 1)
                  : (view == 1 && input[i].view == 1) ? float4(0, 1, 0, 1)
                                                      : float4(0, 0, 1, 1);
        stream.Append(o);
    }
}

float4 PSMain(GSOut input) : SV_Target {
    return input.color;
}
