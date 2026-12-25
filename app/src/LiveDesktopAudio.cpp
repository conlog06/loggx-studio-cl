// Computer-Ton unter Windows: WASAPI-Loopback des Standard-Ausgabegeräts
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ksmedia.h>
#include <mmreg.h>
#endif

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "LiveAudio.h"

#ifdef _WIN32
namespace {
template <class T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    void** out() { return reinterpret_cast<void**>(&p); }
};
}  // namespace

struct DesktopAudio::Impl {
    LiveMixer* mixer = nullptr;
    std::atomic<bool> stop{false};
    std::thread thread;

    // true = Gerät hat gewechselt, neu öffnen
    void capture() {
        Com<IMMDeviceEnumerator> devices;
        Com<IMMDevice> device;
        Com<IAudioClient> client;
        Com<IAudioCaptureClient> reader;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), devices.out()))) return;
        if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device.p))) return;
        LPWSTR id = nullptr;
        device->GetId(&id);
        const std::wstring openId = id ? id : L"";
        CoTaskMemFree(id);
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out()))) return;
        WAVEFORMATEX* f = nullptr;
        if (FAILED(client->GetMixFormat(&f))) return;
        const int ch = f->nChannels, bits = f->wBitsPerSample, rate = static_cast<int>(f->nSamplesPerSec), block = f->nBlockAlign;
        bool isFloat = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) isFloat = IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(f)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        const HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2'000'000, 0, f, nullptr);
        CoTaskMemFree(f);
        if (FAILED(hr) || FAILED(client->GetService(__uuidof(IAudioCaptureClient), reader.out())) || FAILED(client->Start())) return;
        std::vector<float> buf;
        int ticks = 0;
        while (!stop) {
            UINT32 next = 0;
            if (FAILED(reader->GetNextPacketSize(&next))) return;
            if (next == 0) {
                Sleep(8);
                if (++ticks % 125 == 0) {   // Standardgerät gewechselt (Kopfhörer eingesteckt)?
                    Com<IMMDevice> now;
                    LPWSTR nid = nullptr;
                    if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &now.p)) && SUCCEEDED(now->GetId(&nid)) && nid) {
                        const bool changed = openId != nid;
                        CoTaskMemFree(nid);
                        if (changed) break;
                    }
                }
                continue;
            }
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) return;
            buf.assign(static_cast<std::size_t>(frames) * 2, 0.0f);
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT))
                for (UINT32 i = 0; i < frames; ++i)
                    for (int k = 0; k < 2; ++k) {
                        const BYTE* s = data + static_cast<std::size_t>(i) * block + (k < ch ? k : 0) * (bits / 8);
                        float v = 0;
                        if (isFloat && bits == 32) std::memcpy(&v, s, 4);
                        else if (bits == 16) {
                            std::int16_t x;
                            std::memcpy(&x, s, 2);
                            v = x / 32768.0f;
                        } else if (bits == 32) {
                            std::int32_t x;
                            std::memcpy(&x, s, 4);
                            v = static_cast<float>(x / 2147483648.0);
                        }
                        buf[static_cast<std::size_t>(i) * 2 + static_cast<std::size_t>(k)] = v;
                    }
            reader->ReleaseBuffer(frames);
            mixer->push(LiveMixer::Desktop, buf.data(), frames, rate);
        }
        client->Stop();
    }
};

bool DesktopAudio::available() { return true; }

DesktopAudio::DesktopAudio(LiveMixer* mixer) : d(std::make_unique<Impl>()) {
    d->mixer = mixer;
    d->thread = std::thread([i = d.get()] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!i->stop) {
            i->capture();
            for (int k = 0; k < 20 && !i->stop; ++k) Sleep(50);   // kein Gerät oder Wechsel: gleich noch einmal
        }
        if (SUCCEEDED(com)) CoUninitialize();
    });
}

DesktopAudio::~DesktopAudio() {
    d->stop = true;
    d->thread.join();
}
#else
struct DesktopAudio::Impl {};
bool DesktopAudio::available() { return false; }
DesktopAudio::DesktopAudio(LiveMixer*) {}
DesktopAudio::~DesktopAudio() = default;
#endif
