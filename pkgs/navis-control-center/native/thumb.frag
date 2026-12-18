#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 result;
layout(std140, binding = 0) uniform Params {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 extent;
    float fraction;
    float reveal;
    float held;
    float bend;
    float offsetY;
    float thumbInset;
};

float capsule(vec2 p, vec2 halfSize)
{
    p.x -= clamp(p.x, halfSize.y - halfSize.x, halfSize.x - halfSize.y);
    return length(p) - halfSize.y;
}

float coverage(float d)
{
    float pixel = max(fwidth(d), 0.001);
    return 1.0 - smoothstep(-0.55 * pixel, 0.55 * pixel, d);
}

vec4 layer(vec3 color, float a)
{
    return vec4(color * a, a);
}

vec4 over(vec4 fg, vec4 bg)
{
    return fg + (1.0 - fg.a) * bg;
}

void main()
{
    vec2 p = qt_TexCoord0 * extent - extent * 0.5;
    float show = clamp(reveal, 0.0, 1.0);
    float pressure = clamp(held, 0.0, 1.0);
    float trackRadius = 2.15;
    float span = extent.x * 0.5 - 5.0;
    vec2 halfLens = vec2(10.0, 7.75) + vec2(10.0 + abs(bend), 4.5) * pressure;
    float x = (fraction * 2.0 - 1.0) * mix(span, extent.x * 0.5 - thumbInset, show);
    vec2 q = p - vec2(x, offsetY * pressure);
    float d = capsule(q, halfLens);
    float glass = coverage(d);
    // Bend the underlying fill line through the moving thumb. Refraction
    // goes to zero at the lens centre and increases toward the curved lip.
    vec2 axis = vec2(q.x - clamp(q.x, halfLens.y - halfLens.x, halfLens.x - halfLens.y), q.y);
    vec2 normal = axis / max(length(axis), 0.001);
    float lip = exp(min(0.0, d) * 0.48);
    vec2 samplePoint = p - pressure * glass * (q * 0.22 + normal * lip * 3.4);
    float track = coverage(capsule(samplePoint, vec2(span, trackRadius)));
    vec2 tip = vec2(max(samplePoint.x - x + trackRadius, 0.0), samplePoint.y);
    float fill = coverage(length(tip) - trackRadius);
    vec4 line = mix(layer(vec3(0.82, 0.84, 0.87), 0.145), layer(vec3(1.0), 0.91), fill) * track;

    float halo = exp(-max(capsule(q - vec2(0.0, 1.4), halfLens), 0.0) * 0.6);
    vec4 under = over(layer(vec3(0.0), halo * 0.19 * (1.0 - glass)), line);
    float facing = abs(dot(normal, normalize(vec2(-0.43, -0.90))));
    float edge = exp(-pow(abs(d + 0.63) / 0.83, 2.0));
    vec4 thumb = layer(vec3(0.94, 0.97, 1.0), 0.11 + 0.14 * lip);
    thumb = over(layer(vec3(1.0), (0.22 + 0.67 * facing) * edge), thumb);
    thumb = mix(vec4(0.98, 0.98, 0.99, 1.0), thumb, pressure);
    result = mix(line, over(thumb * glass, under), show) * qt_Opacity;
}
