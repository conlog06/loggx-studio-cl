#pragma once

#include <QString>

// Rechnen auf der Grafikkarte über OpenGL 3.3 (Windows, macOS, Linux).
// Muss einmal im GUI-Thread aufgerufen werden: legt einen Vorrat an
// Offscreen-Flächen an, prüft die GPU und meldet die Fabrik bei der Engine an.
// Rückgabe: Name der Grafikkarte oder leer (dann rechnet alles auf der CPU).
QString initGpuRendering();
QString gpuRendererName();
// Nur ein Software-Renderer (llvmpipe, WARP, SwiftShader …)? Dann ist die CPU schneller.
bool gpuIsSoftware();
