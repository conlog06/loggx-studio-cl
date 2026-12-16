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
layout(binding = 1) uniform sampler2D ta;
layout(binding = 2) uniform sampler2D tb;
// p0: type, p, k (Mischanteil für Blur/Pixel), -
vec4 at(sampler2D t, vec2 px) { return texelFetch(t, clamp(ivec2(px), ivec2(0), ivec2(ubuf.tgt.xy) - 1), 0); }
vec4 zoomed(sampler2D t, float z) {
    vec2 c = ubuf.tgt.xy * 0.5;
    vec2 s = (vPix - c) / z + c;
    return texture(t, s / ubuf.tgt.xy);
}
void main() {
    int type = int(ubuf.p[0].x);
    float p = ubuf.p[0].y;
    float W = ubuf.tgt.x, H = ubuf.tgt.y;
    vec2 px = vPix;
    vec4 A = at(ta, px), B = at(tb, px);
    if (type == 2 || type == 3) {   // Abblenden über Schwarz/Weiß
        float col = type == 3 ? 1.0 : 0.0;
        bool first = p < 0.5;
        float k = first ? p * 2.0 : p * 2.0 - 1.0;
        vec4 s = first ? A : B;
        float ws = first ? 1.0 - k : k;
        o = vec4(s.rgb * ws + col * (1.0 - ws), s.a * ws + (1.0 - ws));
    } else if (type == 4) {   // Wischen nach rechts
        float edge = max(1.0, W * 0.03);
        float pos = p * (W + 2.0 * edge) - edge;
        float k = clamp((pos - floor(px.x)) / edge + 0.5, 0.0, 1.0);
        o = mix(A, B, k);
    } else if (type == 5) {   // Schieben nach links
        float sa = floor(px.x) + floor(p * W + 0.5);
        o = sa < W ? at(ta, vec2(sa + 0.5, px.y)) : at(tb, vec2(sa - W + 0.5, px.y));
    } else if (type == 6) {   // Wischen nach oben
        float edge = max(1.0, H * 0.04);
        float pos = p * (H + 2.0 * edge) - edge;
        float k = clamp((pos - (H - 1.0 - floor(px.y))) / edge + 0.5, 0.0, 1.0);
        o = mix(A, B, k);
    } else if (type == 7) {   // Schieben nach oben
        float sy = floor(px.y) + floor(p * H + 0.5);
        o = sy < H ? at(ta, vec2(px.x, sy + 0.5)) : at(tb, vec2(px.x, sy - H + 0.5));
    } else if (type == 8) {   // Kreis aus der Mitte
        float maxR = 0.5 * sqrt(W * W + H * H);
        float edge = max(1.5, H * 0.02);
        float r = p * (maxR + edge);
        float k = clamp((r - length(px - vec2(W, H) * 0.5)) / edge + 0.5, 0.0, 1.0);
        o = mix(A, B, k);
    } else if (type == 9) {   // Zoom
        float mb = clamp((p - 0.2) / 0.6, 0.0, 1.0);
        o = mix(zoomed(ta, 1.0 + 0.6 * p), zoomed(tb, 1.6 - 0.6 * p), mb);
    } else if (type == 10 || type == 11) {   // weich bzw. verpixelt (A/B schon vorbereitet)
        o = mix(A, B, ubuf.p[0].z);
    } else {   // Überblenden
        o = mix(A, B, p);
    }
}
