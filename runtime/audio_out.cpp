// Host audio output: the frames the game submits to the Xbox 360 audio driver (256 samples at 48 kHz,
// 6 channels, big-endian floats, one channel after another) are downmixed to stereo and played through
// WASAPI (shared mode, default output device; Windows converts the rate/format if the device differs).
// NFSC_AUDIO=0 turns it off.
#include "audio_out.h"
#include "log.h"
#include "kernel/thread_cpu.h"
#include "kernel/files.h"
#include "kernel/threads.h"

#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <chrono>
#include <cmath>
#include <cstdio>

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

namespace nfsc::audiohooks { void Report(); }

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

        // Diagnostics, reset by Report(): loudest pre-clamp sample, clamped samples, frames, longest
        // gap between two submits, lowest ring fill seen by the device thread.
        std::atomic<float> gPeak{ 0 };
        std::atomic<uint64_t> gClipped{ 0 }, gFrames{ 0 }, gMaxGapUs{ 0 }, gSilent{ 0 }, gConcealed{ 0 };
        std::atomic<size_t> gMinFill{ SIZE_MAX };
        float gChanPeak[6]{};

        // NFSC_AUDIO_DUMP=start,seconds: write the raw 6-channel frames to nfsc-data/audio-dump.raw
        // (48 kHz, float32 little-endian, interleaved FL FR FC LFE BL BR).
        // NFSC_SILENT_PROBE=10,11 (or 0 for every guest thread): on each all-zero frame, note where those guest threads are (the
        // game's mixer is late); Report() logs the most common places.
        std::mutex gProbeLock;
        std::map<std::string, int> gProbe;
        const std::vector<uint32_t>& probeThreads()
        {
            static const std::vector<uint32_t> ids = [] {
                std::vector<uint32_t> v;
                const char* e = std::getenv("NFSC_SILENT_PROBE");
                if (!e) return v;
                std::stringstream ss(e);
                std::string item;
                while (std::getline(ss, item, ',')) if (!item.empty()) v.push_back(uint32_t(std::stoul(item)));
                return v;
            }();
            return ids;
        }

        FILE* gDump = nullptr;
        double gDumpStart = 0, gDumpEnd = 0;
        std::chrono::steady_clock::time_point gT0 = std::chrono::steady_clock::now();

        std::atomic<uint64_t> gTrimmed{ 0 };  // frames merged away by pop's drift correction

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
            if (gCount < gMinFill) gMinFill = gCount;
            // Clock drift: the game makes audio about 70 ppm faster than the device plays it, so the
            // ring slowly fills (it used to reach 3x the target after about 20 minutes and then skip
            // 80 ms at once). Above 1.5x the target, merge two neighbouring frames into one, once per
            // call (about 100 a second, far more than the drift needs, and inaudible).
            size_t n = std::min(frames, gCount);
            bool trim = gCount > kTargetFrames + kTargetFrames / 2 && n > 1 && gCount > n + 1;
            for (size_t i = 0; i < n; i++)
            {
                float l = gRing[gRead * 2], r = gRing[gRead * 2 + 1];
                if (trim && i == n / 2)
                {
                    gRead = (gRead + 1) % kMaxFrames;
                    l = 0.5f * (l + gRing[gRead * 2]);
                    r = 0.5f * (r + gRing[gRead * 2 + 1]);
                    gCount--;
                    gTrimmed++;
                }
                out[i * 2] = l;
                out[i * 2 + 1] = r;
                gRead = (gRead + 1) % kMaxFrames;
            }
            gCount -= n;
            return n;
        }

        void renderThread()
        {
            nfsc::kernel::NameHostThread(L"audio-out");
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
        static auto last = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        uint64_t gap = std::chrono::duration_cast<std::chrono::microseconds>(now - last).count();
        last = now;
        if (gap > gMaxGapUs) gMaxGapUs = gap;
        static const bool dumpWanted = [] {
            const char* e = std::getenv("NFSC_AUDIO_DUMP");
            if (!e || !*e) return false;
            double a = 0, b = 0;
            if (std::sscanf(e, "%lf,%lf", &a, &b) != 2) return false;
            gDumpStart = a; gDumpEnd = a + b;
            return true;
        }();
        if (dumpWanted)
        {
            double t = std::chrono::duration<double>(now - gT0).count();
            if (t >= gDumpStart && t < gDumpEnd)
            {
                if (!gDump)
                {
                    gDump = std::fopen((files::DataDir() / "audio-dump.raw").string().c_str(), "wb");
                    log("audio: dumping raw 6-channel frames at %.0f s", t);
                }
                if (gDump)
                {
                    float il[256 * 6];
                    for (int i = 0; i < 256; i++)
                        for (int c = 0; c < 6; c++) il[i * 6 + c] = ch[c][i];
                    std::fwrite(il, sizeof(il), 1, gDump);
                }
            }
            else if (gDump && t >= gDumpEnd)
            {
                std::fclose(gDump);
                gDump = nullptr;
                log("audio: dump closed at %.0f s", t);
            }
        }
        float stereo[256 * 2];
        const float k = 0.7071f;
        float peak = 0;
        uint64_t clipped = 0;
        for (int c = 0; c < 6; c++)
            for (int i = 0; i < 256; i++) gChanPeak[c] = std::max(gChanPeak[c], std::abs(ch[c][i]));
        // ITU-style downmix without the LFE channel, with headroom (each 5.1 channel can reach full
        // scale, so the sum can reach about 2.4), then a soft knee above 0.8 instead of a hard clamp.
        constexpr float kGain = 0.7f;
        auto limit = [](float x) {
            float a = std::abs(x);
            if (a <= 0.8f) return x;
            float y = 0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f);
            return x < 0 ? -y : y;
        };
        for (int i = 0; i < 256; i++)
        {
            float l = kGain * (ch[0][i] + k * ch[2][i] + k * ch[4][i]);
            float r = kGain * (ch[1][i] + k * ch[2][i] + k * ch[5][i]);
            peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
            clipped += (std::abs(l) > 0.8f) + (std::abs(r) > 0.8f);
            stereo[i * 2] = limit(l);
            stereo[i * 2 + 1] = limit(r);
        }
        if (peak > gPeak) gPeak = peak;
        if (peak == 0)  // all-zero frame: the game's mixer had nothing ready
        {
            gSilent++;
            if (!probeThreads().empty())
            {
                std::lock_guard g(gProbeLock);
                std::vector<uint32_t> ids = probeThreads();
                if (ids.size() == 1 && ids[0] == 0) ids = kernel::GuestThreadIds();  // NFSC_SILENT_PROBE=0: all
                for (uint32_t id : ids)
                {
                    if (id == kernel::CurrentThreadId()) continue;
                    std::string d = kernel::DescribeGuestThread(id);
                    if (auto close = d.find("] "); close != std::string::npos) d = d.substr(close + 2);  // drop ctr/r3
                    if (d.size() > 80) d.resize(80);  // lr and the first few callers
                    std::string where = "thread " + std::to_string(id) + ": " + d;
                    if (gProbe.size() < 200 || gProbe.count(where)) gProbe[where]++;
                }
            }
        }
        gClipped += clipped;
        gFrames++;
        // Dropout concealment: XAudio submits an all-zero frame when its mixer is late (in free roam a
        // few times a second, inside a scalar IIR filter loop of the game's). A 5 ms hole in an engine
        // sound is a click. Up to six such frames (32 ms) in a row after sound are replaced by the previous frame
        // played backwards: it starts on the last sample played, so there is no step at the start.
        // NFSC_AUDIO_CONCEAL=0 turns it off.
        static const bool conceal = [] { const char* e = std::getenv("NFSC_AUDIO_CONCEAL"); return !(e && *e == '0'); }();
        static float lastFrame[256 * 2];
        static float lastPeak = 0;
        static int concealRun = 0;
        if (conceal && peak == 0 && lastPeak > 0.002f && concealRun < 6)
        {
            for (int i = 0; i < 256; i++)
            {
                stereo[i * 2] = lastFrame[(255 - i) * 2];
                stereo[i * 2 + 1] = lastFrame[(255 - i) * 2 + 1];
            }
            concealRun++;
            gConcealed++;
        }
        else
        {
            if (peak != 0) concealRun = 0;
            lastPeak = peak;
        }
        std::memcpy(lastFrame, stereo, sizeof lastFrame);
        push(stereo, 256);
        gStarted = true;
    }

    void Report()
    {
        nfsc::audiohooks::Report();
        if (gStarted)
        {
            log("audio: %llu underruns, %llu frames dropped, %llu merged for clock drift so far; last 10 s: %llu submits (%llu silent, %llu concealed), longest gap %.1f ms, "
                "lowest buffer %zu samples, peak %.2f, %llu samples limited; channel peaks %.2f %.2f %.2f %.2f %.2f %.2f",
                (unsigned long long)gUnderruns.load(), (unsigned long long)gDropped.load(), (unsigned long long)gTrimmed.load(),
                (unsigned long long)gFrames.exchange(0), (unsigned long long)gSilent.exchange(0), (unsigned long long)gConcealed.exchange(0), gMaxGapUs.exchange(0) / 1000.0, gMinFill.exchange(SIZE_MAX),
                gPeak.exchange(0), (unsigned long long)gClipped.exchange(0), gChanPeak[0], gChanPeak[1], gChanPeak[2],
                gChanPeak[3], gChanPeak[4], gChanPeak[5]);
            for (float& p : gChanPeak) p = 0;
            std::vector<std::pair<int, std::string>> top;
            {
                std::lock_guard g(gProbeLock);
                for (auto& [k, n] : gProbe) top.push_back({ n, k });
                gProbe.clear();
            }
            std::sort(top.rbegin(), top.rend());
            for (size_t i = 0; i < top.size() && i < 16; i++) log("audio: silent-frame probe %4d x %s", top[i].first, top[i].second.c_str());
        }
    }
}
#else
namespace nfsc::audio
{
    void SubmitFrame(const uint8_t*) {}
    void Report() {}
}
#endif
