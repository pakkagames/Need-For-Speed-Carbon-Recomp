// Host audio output: the frames the game submits to the Xbox 360 audio driver (256 samples at 48 kHz,
// 6 channels, big-endian floats, one channel after another) are downmixed to stereo and played through
// WASAPI (shared mode, default output device; Windows converts the rate/format if the device differs).
// NFSC_AUDIO=0 turns it off.
#include "audio_out.h"
#include "log.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#pragma comment(lib, "ole32.lib")

namespace nfsc::audio
{
    namespace
    {
        constexpr uint32_t kRate = 48000;
        constexpr size_t kMaxFrames = kRate / 4;     // ring: at most 250 ms buffered
        constexpr size_t kTargetFrames = kRate / 25; // keep about 40 ms ahead of the device

        std::mutex gLock;
        std::vector<float> gRing(kMaxFrames * 2);  // stereo frames
        size_t gRead = 0, gCount = 0;
        std::atomic<bool> gStarted{ false }, gFailed{ false };
        std::atomic<uint64_t> gUnderruns{ 0 }, gDropped{ 0 };

        void push(const float* stereo, size_t frames)
        {
            std::lock_guard lock(gLock);
            for (size_t i = 0; i < frames; i++)
            {
                if (gCount == kMaxFrames)
                {
                    gRead = (gRead + 1) % kMaxFrames;  // full: drop the oldest frame
                    gCount--;
                    gDropped++;
                }
                size_t w = (gRead + gCount) % kMaxFrames;
                gRing[w * 2] = stereo[i * 2];
                gRing[w * 2 + 1] = stereo[i * 2 + 1];
                gCount++;
            }
        }

        size_t pop(float* out, size_t frames)
        {
            std::lock_guard lock(gLock);
            // If far ahead (the game's 187.5 Hz pacing runs a little fast against the device clock),
            // skip down to the target so latency doesn't grow.
            if (gCount > kTargetFrames * 3)
            {
                size_t skip = gCount - kTargetFrames;
                gRead = (gRead + skip) % kMaxFrames;
                gCount -= skip;
                gDropped += skip;
            }
            size_t n = std::min(frames, gCount);
            for (size_t i = 0; i < n; i++)
            {
                out[i * 2] = gRing[gRead * 2];
                out[i * 2 + 1] = gRing[gRead * 2 + 1];
                gRead = (gRead + 1) % kMaxFrames;
            }
            gCount -= n;
            return n;
        }

        void renderThread()
        {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* device = nullptr;
            IAudioClient* client = nullptr;
            IAudioRenderClient* render = nullptr;
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            WAVEFORMATEX format{};
            format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            format.nChannels = 2;
            format.nSamplesPerSec = kRate;
            format.wBitsPerSample = 32;
            format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
            format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                          reinterpret_cast<void**>(&enumerator));
            if (SUCCEEDED(hr)) hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
            if (SUCCEEDED(hr)) hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
            if (SUCCEEDED(hr))
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                        200000 /* 20 ms buffer, in 100 ns */, 0, &format, nullptr);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(event);
            if (SUCCEEDED(hr)) hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
            UINT32 bufferFrames = 0;
            if (SUCCEEDED(hr)) hr = client->GetBufferSize(&bufferFrames);
            if (SUCCEEDED(hr)) hr = client->Start();
            if (FAILED(hr))
            {
                gFailed = true;
                log("audio: WASAPI output failed (0x%08lX); no sound", (unsigned long)hr);
                return;
            }
            log("audio: playing through WASAPI (shared, 48 kHz stereo, device buffer %u frames)", bufferFrames);
            std::vector<float> scratch(size_t(bufferFrames) * 2);
            for (;;)
            {
                WaitForSingleObject(event, 50);
                UINT32 padding = 0;
                if (FAILED(client->GetCurrentPadding(&padding))) continue;
                UINT32 free = bufferFrames - padding;
                if (!free) continue;
                BYTE* data = nullptr;
                if (FAILED(render->GetBuffer(free, &data))) continue;
                size_t got = pop(scratch.data(), free);
                if (got < free)
                {
                    std::fill(scratch.begin() + got * 2, scratch.begin() + size_t(free) * 2, 0.0f);
                    if (gStarted) gUnderruns++;
                }
                std::memcpy(data, scratch.data(), size_t(free) * 2 * sizeof(float));
                render->ReleaseBuffer(free, 0);
            }
        }
    }

    void SubmitFrame(const uint8_t* guestSamples)
    {
        static const bool enabled = [] { const char* e = std::getenv("NFSC_AUDIO"); return !(e && *e == '0'); }();
        if (!enabled || gFailed) return;
        static std::once_flag once;
        std::call_once(once, [] { std::thread(renderThread).detach(); });
        // 6 channels x 256 samples, big-endian floats, channel-major: FL, FR, FC, LFE, BL (SL), BR (SR).
        float ch[6][256];
        for (int c = 0; c < 6; c++)
            for (int i = 0; i < 256; i++)
            {
                uint32_t bits;
                std::memcpy(&bits, guestSamples + (size_t(c) * 256 + i) * 4, 4);
                bits = _byteswap_ulong(bits);
                std::memcpy(&ch[c][i], &bits, 4);
            }
        float stereo[256 * 2];
        const float k = 0.7071f;
        for (int i = 0; i < 256; i++)
        {
            float l = ch[0][i] + k * ch[2][i] + k * ch[4][i] + 0.5f * ch[3][i];
            float r = ch[1][i] + k * ch[2][i] + k * ch[5][i] + 0.5f * ch[3][i];
            stereo[i * 2] = std::clamp(l, -1.0f, 1.0f);
            stereo[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
        }
        push(stereo, 256);
        gStarted = true;
    }

    void Report()
    {
        if (gStarted)
            log("audio: %llu underruns, %llu frames dropped so far", (unsigned long long)gUnderruns.load(),
                (unsigned long long)gDropped.load());
    }
}
#else
namespace nfsc::audio
{
    void SubmitFrame(const uint8_t*) {}
    void Report() {}
}
#endif
