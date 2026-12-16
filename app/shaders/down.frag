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
// p0.x: Faktor (Blockgröße)
void main() {
    int f = int(ubuf.p[0].x);
    ivec2 sz = ivec2(ubuf.src.xy);
    ivec2 b = ivec2(vPix) * f;
    vec4 acc = vec4(0.0);
    float n = 0.0;
    for (int j = 0; j < f; ++j)
        for (int i = 0; i < f; ++i) {
            ivec2 q = b + ivec2(i, j);
            if (q.x < sz.x && q.y < sz.y) { acc += texelFetch(tex, q, 0); n += 1.0; }
        }
    o = acc / max(n, 1.0);
}
