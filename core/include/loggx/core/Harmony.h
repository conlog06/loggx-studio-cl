// Akkorde, Arpeggios und Tonleitern für den Musik-Editor.
#pragma once

#include <string>
#include <vector>

#include "loggx/core/Project.h"

namespace loggx {

enum class ChordStyle { Hold, Quarters, Offbeat, Strum, ArpUp, ArpDown, ArpUpDown, ArpRandom };

struct ChordSettings {
    int root = 0;               // Grundton der Tonart, 0 = C … 11 = H
    bool minor = false;
    int progression = 0;        // Index in chordProgressions()
    bool sevenths = false;      // Septakkorde
    double beatsPerChord = 4;
    ChordStyle style = ChordStyle::Hold;
    double arpStep = 0.5;       // in Schlägen (0,5 = Achtel)
    int octaves = 1;            // Arpeggio über 1–3 Oktaven
    int octave = 4;             // Lage (4 = um das mittlere C)
    bool bass = true;           // Grundton zwei Oktaven tiefer
    double velocity = 0.75;
};

struct ChordProgression {
    std::string name;
    std::vector<int> degrees;   // Stufen 0–6
    bool blues = false;         // Dur-Septakkorde auf I, IV und V
};

const std::vector<ChordProgression>& chordProgressions();
// Namen der Akkorde, z. B. {"Am", "F", "C", "G"}
std::vector<std::string> chordNames(const ChordSettings& s);
// Noten ab `from` bis `from + length` (Folge wird wiederholt); beat = Länge eines Schlags
std::vector<Note> makeChords(const ChordSettings& s, TimeUs beat, TimeUs from, TimeUs length);
// Liegende Akkorde in ein Arpeggio verwandeln (style: ArpUp … ArpRandom)
std::vector<Note> arpeggiate(const std::vector<Note>& notes, ChordStyle style, TimeUs step, int octaves);
// Töne außerhalb der Tonleiter auf den nächsten passenden schieben; Rückgabe: Anzahl geändert
int snapToScale(std::vector<Note>& notes, int root, bool minor);

}  // namespace loggx
