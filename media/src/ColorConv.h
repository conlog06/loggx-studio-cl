// HDR-Farbumrechnung (PQ/HLG ↔ SDR) mit Tabellen; intern, von Readers und Exporter genutzt
#pragma once

#include <cstddef>
#include <cstdint>

namespace loggx::color {

enum class Transfer { Sdr, Pq, Hlg };

// 16-Bit-RGBA (aus sws, volle Signalwerte) → 8-Bit-RGBA im Ziel-Farbraum
// src2020: Quelle hat BT.2020-Primärfarben; toHlg: Ziel HLG/BT.2020, sonst SDR/BT.709
void convert16(const std::uint16_t* src, std::uint8_t* dst, std::size_t pixels, Transfer tf, bool src2020, bool toHlg);

}  // namespace loggx::color
