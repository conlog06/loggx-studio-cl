#include "LiveAudio.h"

#include <QAudioSource>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

void LiveMixer::push(Channel c, const float* in, std::size_t frames, int rate) {
    if (frames == 0 || rate < 8000) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    Line& l = m_lines[c];
    if (rate == kRate) {
        l.fifo.insert(l.fifo.end(), in, in + frames * 2);
    } else {   // linear auf 48 kHz
        const double step = static_cast<double>(rate) / kRate;
        double p = l.phase;   // Lage zwischen last (−1) und in[0] (0) …
        for (; p < static_cast<double>(frames); p += step) {
            const auto i = static_cast<std::ptrdiff_t>(std::floor(p));
            const auto f = static_cast<float>(p - static_cast<double>(i));
            for (int k = 0; k < 2; ++k) {
                const float a = i <= 0 ? l.last[k] : in[(i - 1) * 2 + k], b = in[i * 2 + k];
                l.fifo.push_back(a + (b - a) * f);
            }
        }
        l.phase = p - static_cast<double>(frames);
        l.last[0] = in[frames * 2 - 2];
        l.last[1] = in[frames * 2 - 1];
    }
    // Uhren laufen auseinander oder der Abnehmer hing: auf kurzen Vorrat kürzen
    const auto target = static_cast<std::size_t>((0.06 + l.s.delayMs / 1000) * kRate);
    const std::size_t have = l.fifo.size() / 2;
    if (have > target + kRate / 4) l.fifo.erase(l.fifo.begin(), l.fifo.begin() + static_cast<std::ptrdiff_t>((have - target) * 2));
}

void LiveMixer::mix(float* out, std::size_t frames) {
    std::fill(out, out + frames * 2, 0.0f);
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto peakUp = [](std::atomic<float>& p, float v) {
        if (v > p.load()) p = v;
    };
    for (int c = 0; c < kChannels; ++c) {
        Line& l = m_lines[c];
        const std::size_t have = l.fifo.size() / 2;
        const auto target = c == Media ? std::size_t{0} : static_cast<std::size_t>((0.06 + l.s.delayMs / 1000) * kRate);
        if (!l.primed && have >= target && have > 0) l.primed = true;
        if (!l.primed) continue;
        const std::size_t n = std::min(have, frames);
        const float goal = l.s.mute ? 0.0f : static_cast<float>(std::pow(10.0, l.s.db / 20));
        const float open = static_cast<float>(std::pow(10.0, l.s.gateDb / 20));
        float peak = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const float a = l.fifo[i * 2], b = l.fifo[i * 2 + 1], m = std::max(std::abs(a), std::abs(b));
            if (l.s.gate) {   // schnell auf, 250 ms halten, sanft zu
                if (m > open) l.hold = kRate / 4;
                else if (l.hold > 0) --l.hold;
                l.gate += ((l.hold > 0 ? 1.0f : 0.0f) - l.gate) * (l.hold > 0 ? 0.01f : 0.0005f);
            } else l.gate = 1;
            l.gain += (goal - l.gain) * 0.002f;   // Regler ohne Knacken
            const float g = l.gain * l.gate;
            out[i * 2] += a * g;
            out[i * 2 + 1] += b * g;
            peak = std::max(peak, m * g);
        }
        l.fifo.erase(l.fifo.begin(), l.fifo.begin() + static_cast<std::ptrdiff_t>(n * 2));
        if (n < frames) l.primed = false;   // leer gelaufen: neuen Vorrat sammeln
        peakUp(m_peak[c], peak);
    }
    float peak = 0;
    for (std::size_t i = 0; i < frames; ++i) {   // Begrenzer gegen Übersteuern
        const float m = std::max(std::abs(out[i * 2]), std::abs(out[i * 2 + 1]));
        m_limit = std::max(m, m_limit * 0.9997f);
        const float g = m_limit > 0.95f ? 0.95f / m_limit : 1.0f;
        out[i * 2] *= g;
        out[i * 2 + 1] *= g;
        peak = std::max(peak, m * g);
    }
    peakUp(m_peak[kChannels], peak);
}

void LiveMixer::clear(Channel c) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lines[c].fifo.clear();
    m_lines[c].primed = false;
}

void LiveMixer::set(Channel c, const Settings& s) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (s.delayMs != m_lines[c].s.delayMs) m_lines[c].primed = false;
    m_lines[c].s = s;
}

LiveMixer::Settings LiveMixer::settings(Channel c) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lines[c].s;
}

double LiveMixer::takePeak(int c) { return m_peak[std::clamp(c, 0, static_cast<int>(kChannels))].exchange(0.0f); }

// ------------------------------------------------------------ Eingang

LiveAudioInput::LiveAudioInput(LiveMixer* mixer, LiveMixer::Channel channel, QObject* parent) : QIODevice(parent), m_mixer(mixer), m_channel(channel) {}
LiveAudioInput::~LiveAudioInput() { end(); }

bool LiveAudioInput::begin(const QAudioDevice& device, QString* error) {
    end();
    if (device.isNull()) {
        if (error) *error = tr("Kein Audioeingang gefunden");
        return false;
    }
    QAudioFormat f;
    f.setSampleRate(LiveMixer::kRate);
    f.setChannelCount(std::clamp(device.maximumChannelCount(), 1, 2));
    f.setSampleFormat(QAudioFormat::Float);
    if (!device.isFormatSupported(f)) f.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(f)) f = device.preferredFormat();
    open(QIODevice::WriteOnly);
    m_source = new QAudioSource(device, f, this);
    m_source->start(this);
    if (m_source->error() != QAudio::NoError) {
        if (error) *error = tr("Der Audioeingang lässt sich nicht öffnen");
        end();
        return false;
    }
    return true;
}

void LiveAudioInput::end() {
    if (m_source) {
        m_source->stop();
        delete m_source;
        m_source = nullptr;
    }
    m_rest.clear();
    if (isOpen()) close();
}

qint64 LiveAudioInput::writeData(const char* data, qint64 len) {
    if (!m_source) return len;
    const QAudioFormat f = m_source->format();
    const int ch = std::max(1, f.channelCount()), bytes = std::max(1, f.bytesPerSample());
    m_rest.append(data, static_cast<qsizetype>(len));
    const auto frames = static_cast<std::size_t>(m_rest.size() / (ch * bytes));
    m_buf.resize(frames * 2);
    const char* p = m_rest.constData();
    for (std::size_t i = 0; i < frames; ++i)
        for (int k = 0; k < 2; ++k)
            m_buf[i * 2 + static_cast<std::size_t>(k)] = f.normalizedSampleValue(p + (i * static_cast<std::size_t>(ch) + static_cast<std::size_t>(std::min(k, ch - 1))) * static_cast<std::size_t>(bytes));
    m_rest.remove(0, static_cast<qsizetype>(frames) * ch * bytes);
    m_mixer->push(m_channel, m_buf.data(), frames, f.sampleRate());
    return len;
}
