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
// p0: rgbShift, sepia, invert, vignette   p1: grain, seed(float), -, -
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
float hash(vec2 p, float s) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031 + s * 0.000123);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
void main() {
    ivec2 sz = ivec2(ubuf.src.xy);
    ivec2 q = ivec2(vPix);
    vec4 c = texelFetch(tex, q, 0);
    vec3 v = straight(c);
    int sh = int(ubuf.p[0].x);
    if (sh > 0) {
        v.r = straight(texelFetch(tex, ivec2(clamp(q.x + sh, 0, sz.x - 1), q.y), 0)).r;
        v.b = straight(texelFetch(tex, ivec2(clamp(q.x - sh, 0, sz.x - 1), q.y), 0)).b;
    }
    float sep = ubuf.p[0].y;
    if (sep > 0.0) {
        vec3 s = min(vec3(1.0), vec3(dot(v, vec3(101.0, 197.0, 48.0)), dot(v, vec3(89.0, 176.0, 43.0)), dot(v, vec3(70.0, 137.0, 34.0))) / 256.0);
        v = v + (s - v) * sep;
    }
    if (ubuf.p[0].z > 0.5) v = 1.0 - v;
    float vig = ubuf.p[0].w;
    if (vig > 0.0) {
        vec2 n = (vPix / ubuf.src.xy) * 2.0 - 1.0;
        float d = sqrt(dot(n, n) * 0.5);
        float t = clamp((d - 0.35) / 0.65, 0.0, 1.0);
        t = t * t * (3.0 - 2.0 * t);
        v *= 1.0 - vig * t;
    }
    float gr = ubuf.p[1].x;
    if (gr > 0.0) {
        float nse = hash(vPix, ubuf.p[1].y) + hash(vPix + 17.0, ubuf.p[1].y) - 1.0;   // ≈ Dreieck −1…1
        v = clamp(v + nse * gr * 60.0 / 255.0, 0.0, 1.0);
    }
    o = vec4(v * c.a, c.a);
}
