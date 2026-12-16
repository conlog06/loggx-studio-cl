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
// p0: opacity, masked, shape, invert   p1: mc.xy, mhalf.xy   p2.x: feather
void main() {
    vec4 c = texture(tex, vUv) * ubuf.p[0].x;
    if (ubuf.src.z > 0.5) {   // Rand der Ebene läuft über einen Pixel ins Transparente (wie die CPU)
        vec2 e = min(vUv, 1.0 - vUv) * ubuf.src.xy + 0.5;
        c *= clamp(e.x, 0.0, 1.0) * clamp(e.y, 0.0, 1.0);
    }
    if (ubuf.p[0].y > 0.5) {
        vec2 p = vPix - ubuf.p[1].xy;
        vec2 hh = ubuf.p[1].zw;
        float dist;
        if (ubuf.p[0].z < 1.5) dist = max(abs(p.x) - hh.x, abs(p.y) - hh.y);
        else dist = (length(p / hh) - 1.0) * min(hh.x, hh.y);
        float a = clamp(0.5 - dist / ubuf.p[2].x, 0.0, 1.0);
        a = a * a * (3.0 - 2.0 * a);
        if (ubuf.p[0].w > 0.5) a = 1.0 - a;
        c *= a;
    }
    o = c;
}
