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
layout(binding = 2) uniform sampler2D lut;   // size*size × size, Blau-Scheiben nebeneinander
// p0: mulc.rgb, grade   p1: gain, lift, invGamma, contrast   p2: sat, lutMix, lutSize, chroma
// p3: kcb, kcr, tol, soft   p4: greenKey, blueKey, mirrorH, mirrorV   p5: lutMin.xyz   p6: lutMax.xyz
vec3 lutAt(vec3 c) {
    float n = ubuf.p[2].z;
    vec3 v = clamp((c - ubuf.p[5].xyz) / max(ubuf.p[6].xyz - ubuf.p[5].xyz, vec3(1e-6)), 0.0, 1.0) * (n - 1.0);
    float b0 = min(floor(v.b), n - 2.0);
    float fb = v.b - b0;
    vec2 tsz = vec2(n * n, n);
    vec2 uv0 = vec2(b0 * n + v.r + 0.5, v.g + 0.5) / tsz;
    vec2 uv1 = vec2((b0 + 1.0) * n + v.r + 0.5, v.g + 0.5) / tsz;
    return mix(texture(lut, uv0).rgb, texture(lut, uv1).rgb, fb);
}
void main() {
    ivec2 sz = ivec2(ubuf.src.xy);
    ivec2 q = ivec2(vPix);
    if (ubuf.p[4].z > 0.5) q.x = sz.x - 1 - q.x;
    if (ubuf.p[4].w > 0.5) q.y = sz.y - 1 - q.y;
    vec4 c = texelFetch(tex, clamp(q, ivec2(0), sz - 1), 0);
    vec3 v = c.rgb;
    if (ubuf.p[0].w > 0.5) {
        v *= ubuf.p[0].rgb;
        v = ubuf.p[1].x * (v + ubuf.p[1].y * (1.0 - v));
        v = pow(max(v, vec3(0.0)), vec3(ubuf.p[1].z));
        v = clamp((v - 0.5) * ubuf.p[1].w + 0.5, 0.0, 1.0);
        float sat = ubuf.p[2].x, lmix = ubuf.p[2].y;
        if (lmix <= 0.0) {
            v = floor(v * 255.0 + 0.5) / 255.0;   // wie die 8-Bit-Tabelle der CPU
            if (sat != 1.0) {
                float l = dot(v, vec3(54.0, 183.0, 19.0) / 256.0);
                v = clamp(l + (v - l) * sat, 0.0, 1.0);
            }
        } else {
            if (sat != 1.0) {
                float l = dot(v, vec3(0.2126, 0.7152, 0.0722));
                v = l + (v - l) * sat;
            }
            v = clamp(v + (lutAt(clamp(v, 0.0, 1.0)) - v) * lmix, 0.0, 1.0);
        }
    }
    float a = c.a;
    if (ubuf.p[2].w > 0.5) {   // Chroma Key (Abstand in Cb/Cr)
        float cb = -0.1146 * v.r - 0.3854 * v.g + 0.5 * v.b;
        float cr = 0.5 * v.r - 0.4542 * v.g - 0.0458 * v.b;
        float d = length(vec2(cb - ubuf.p[3].x, cr - ubuf.p[3].y));
        float k = clamp((d - ubuf.p[3].z) / ubuf.p[3].w, 0.0, 1.0);
        k = k * k * (3.0 - 2.0 * k);
        if (k < 1.0) {
            if (ubuf.p[4].x > 0.5) v.g = min(v.g, max(v.r, v.b));
            else if (ubuf.p[4].y > 0.5) v.b = min(v.b, max(v.r, v.g));
        }
        a *= k;
    }
    o = vec4(v * a, a);
}
