// A geometry shader with two streams of points where stream 1 is the one that is drawn: stream 0
// gets a red point, stream 1 a blue and a green one. Only the blue and the green may be seen.
struct VSOut {
    float4 position : SV_Position;
};

struct Point {
    float4 position : SV_Position;
    float4 color : COLOR0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut output;
    output.position = float4(0.0, 0.0, 0.0, 1.0);
    return output;
}

// An 8 by 8 target: pixel (x, y) has its center at ((x + 0.5) / 4 - 1, 1 - (y + 0.5) / 4).
[maxvertexcount(3)]
void GSMain(point VSOut input[1], inout PointStream<Point> first, inout PointStream<Point> second) {
    Point p;
    p.position = float4(-0.625, 0.625, 0.0, 1.0); // pixel (1, 1)
    p.color = float4(1, 0, 0, 1);
    first.Append(p);
    p.position = float4(0.625, -0.625, 0.0, 1.0); // pixel (6, 6)
    p.color = float4(0, 0, 1, 1);
    second.Append(p);
    p.position = float4(-0.375, -0.375, 0.0, 1.0); // pixel (2, 5)
    p.color = float4(0, 1, 0, 1);
    second.Append(p);
}

float4 PSMain(Point input) : SV_Target {
    return input.color;
}
