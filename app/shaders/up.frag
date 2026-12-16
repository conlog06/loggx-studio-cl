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
// p0.x: Faktor; p0.y: 1 = nächster Nachbar (Blöcke), 0 = linear
void main() {
    float f = ubuf.p[0].x;
    if (ubuf.p[0].y > 0.5) {
        o = texelFetch(tex, clamp(ivec2(vPix / f), ivec2(0), ivec2(ubuf.src.xy) - 1), 0);
    } else {
        vec2 s = vPix / f;
        o = texture(tex, s / ubuf.src.xy);
    }
}
