#version 440
layout(location = 0) in vec2 pos;   // Pixel im Ziel (Zeile 0 = erste Datenzeile)
layout(location = 1) in vec2 uv;
layout(location = 0) out vec2 vUv;
layout(location = 1) out vec2 vPix;
// Gemeinsamer Uniform-Block aller Durchgänge (std140)
layout(std140, binding = 0) uniform Buf {
    vec4 tgt;      // x,y = Zielgröße in Pixeln; z = 1: Y für NDC umdrehen; w = frei
    vec4 src;      // x,y = Größe der Quelle 1; z,w = Größe der Quelle 2
    vec4 p[10];    // Parameter je Durchgang
} ubuf;
void main() {
    vUv = uv;
    vPix = pos;
    float y = pos.y / ubuf.tgt.y * 2.0 - 1.0;
    if (ubuf.tgt.z > 0.5) y = -y;
    gl_Position = vec4(pos.x / ubuf.tgt.x * 2.0 - 1.0, y, 0.0, 1.0);
}
