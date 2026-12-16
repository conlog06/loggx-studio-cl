#version 440
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vPix;
layout(location = 0) out vec4 o;
// Gemeinsamer Uniform-Block aller Durchgänge (std140)
layout(std140, binding = 0) uniform Buf {
    vec4 tgt;      // x,y = Zielgröße in Pixeln; z = 1: Y für NDC umdrehen; w = frei
    vec4 src;      // x,y = Größe der Quelle 1; z,w = Größe der Quelle 2
    vec4 p[10];    // Parameter je Durchgang
} ubuf;
layout(binding = 1) uniform sampler2D tex;
// p0: dir.xy, sigma, radius
void main() {
    ivec2 sz = ivec2(ubuf.src.xy);
    ivec2 p = ivec2(vPix);
    ivec2 dir = ivec2(ubuf.p[0].xy);
    float sigma = ubuf.p[0].z;
    int radius = int(ubuf.p[0].w);
    float k = -0.5 / (sigma * sigma);
    vec4 acc = vec4(0.0);
    float ws = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        float w = exp(float(i * i) * k);
        acc += w * texelFetch(tex, clamp(p + dir * i, ivec2(0), sz - 1), 0);
        ws += w;
    }
    o = acc / ws;
}
