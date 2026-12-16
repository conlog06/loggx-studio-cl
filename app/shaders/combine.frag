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
layout(binding = 1) uniform sampler2D tex;    // Original (vormultipliziert)
layout(binding = 2) uniform sampler2D soft;   // weich (gleich groß)
// p0.x: Modus 0 = Schärfen, 1 = Leuchten, 2 = Helligkeitsauszug; p0.y: Stärke
void main() {
    ivec2 q = ivec2(vPix);
    vec4 c = texelFetch(tex, q, 0);
    int mode = int(ubuf.p[0].x);
    vec3 v = c.a > 0.0 ? c.rgb / c.a : vec3(0.0);
    if (mode == 2) {   // helle Stellen für das Leuchten
        float l = dot(floor(v * 255.0 + 0.5), vec3(54.0, 183.0, 19.0) / 256.0);
        float keep = clamp((l - 150.0) * 3.0, 0.0, 255.0) / 256.0;
        o = vec4(v * keep, 1.0);
        return;
    }
    vec4 s = texelFetch(soft, q, 0);
    if (mode == 0) {
        vec3 sv = s.a > 0.0 ? s.rgb / s.a : vec3(0.0);
        v = clamp(v + (v - sv) * ubuf.p[0].y * 2.5, 0.0, 1.0);
    } else {
        vec3 g = min(vec3(1.0), s.rgb * ubuf.p[0].y * 1.5);
        v = 1.0 - (1.0 - v) * (1.0 - g);
    }
    o = vec4(v * c.a, c.a);
}
