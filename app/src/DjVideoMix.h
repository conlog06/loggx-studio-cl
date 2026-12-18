// Video-DJ: Bild beider Decks (Musikvideos) nach Fader/Crossfader mischen.
// Eigene Decoder – je Thread eine Instanz (UI, Stream).
#pragma once

#include <QImage>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "loggx/media/Media.h"

namespace loggx {
class DjMixer;
}

class DjVideoMix {
public:
    // Gemischtes Bild in w×h (schwarz, wenn kein Deck Video hat); hasVideo meldet, ob eins da war
    QImage render(const loggx::DjMixer& mixer, int w, int h, bool* hasVideo = nullptr);
    // Gewicht je Deck (0..1): spielt bzw. steht, Fader, Crossfader-Seite
    static std::array<double, 2> weights(const loggx::DjMixer& mixer);

private:
    struct Deck {
        std::string path;
        bool video = false;
        std::unique_ptr<loggx::VideoReader> reader;
        std::vector<std::uint8_t> px;
        int w = 0, h = 0;
    };
    std::array<Deck, 2> m_decks;
};
