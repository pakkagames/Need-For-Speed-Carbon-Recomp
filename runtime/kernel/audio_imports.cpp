// Audio imports: XMA decoder contexts and the XAudio render driver.
//
// Silent for now. XMA contexts are real blocks of guest memory; a stand-in decoder consumes their input
// packets and writes silence, so sounds play through and finish. The render
// driver calls the game's frame callback at the hardware rate and drops the frames it gets. Real audio needs an XMA decoder (e.g. FFmpeg's) and a
// host audio backend.
#include <cstdlib>
#include "guest.h"
#include "thread_cpu.h"
#include "../import_stats.h"
#ifdef NFSC_HAVE_FFMPEG
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
}
#include <algorithm>
#include <string>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>
#endif
#include "objects.h"
#include "../log.h"
#include "../audio_out.h"

#include "threads.h"
#include "gpu.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <condition_variable>
#include <thread>

using namespace nfsc;

namespace
{
    // ---- XMA decoder contexts ----
    // XMA_CONTEXT_DATA (64 bytes, big-endian dwords; layout as in Xenia's apu/xma_context.h):
    //   0: input 0 packet count (12) | loop count (8) | input 0 valid (bit 20) | input 1 valid (bit 21)
    //      | output block count (5, bits 22-26) | output write offset (5, bits 27-31)
    //   1: input 1 packet count (12) | ... | output valid (bit 31)
    //   2: input read offset in bits (26)       5: input 0 address    6: input 1 address
    //   4: ... current input buffer (bit 31)   7: output address     9: output read offset (5)
    // The "decoder" below consumes valid input packets and fills the output ring with silence, so
    // sounds play through and finish (there is no real XMA decoding yet).
    constexpr uint32_t kXmaContextSize = 0x40;

    uint32_t field(uint32_t v, int shift, int bits) { return (v >> shift) & ((1u << bits) - 1); }
    uint32_t withField(uint32_t v, int shift, int bits, uint32_t x)
    {
        uint32_t mask = ((1u << bits) - 1) << shift;
        return (v & ~mask) | ((x << shift) & mask);
    }

    // Each 2 KB XMA packet's header gives the number of frames that start in it (top 6 bits of its
    // first byte); a frame is 512 samples per channel, i.e. 1 KB (4 blocks) of 16-bit PCM per channel.
    // The game counts samples from the same headers, so the silence produced here has to match.
#ifdef NFSC_HAVE_FFMPEG
    // Real decoding with FFmpeg's XMA2 decoder (as Xenia does): whole 2 KB packets in, 16-bit
    // big-endian interleaved PCM out, queued until the output ring has room.
    struct XmaDecoder
    {
        AVCodecContext* codec = nullptr;
        AVPacket* packet = nullptr;
        AVFrame* frame = nullptr;
        int channels = 0, rate = 0;
        std::vector<uint8_t> pending;
        size_t pendingPos = 0;
        bool failed = false;
        ~XmaDecoder() { close(); }
        void close()
        {
            if (codec) avcodec_free_context(&codec);
            if (packet) av_packet_free(&packet);
            if (frame) av_frame_free(&frame);
            pending.clear(); pendingPos = 0;
        }
        bool open(int ch, int sampleRate)
        {
            close();
            failed = false;
            static std::atomic<uint64_t> opens{0};
            uint64_t n = ++opens;
            if ((n & (n - 1)) == 0) log("xma: decoder opened %llu times", (unsigned long long)n);
            channels = ch; rate = sampleRate;
            const AVCodec* xma2 = avcodec_find_decoder(AV_CODEC_ID_XMA2);
            if (!xma2) { failed = true; return false; }
            codec = avcodec_alloc_context3(xma2);
            codec->sample_rate = sampleRate;
            av_channel_layout_default(&codec->ch_layout, ch);
            codec->block_align = 2048;
            // An XMA2WAVEFORMATEX's worth of extradata (34 bytes).
            codec->extradata = static_cast<uint8_t*>(av_mallocz(34 + AV_INPUT_BUFFER_PADDING_SIZE));
            codec->extradata_size = 34;
            // XMA2WAVEFORMATEX: number of streams (16-bit LE), then the channel mask (32-bit LE).
            codec->extradata[0] = 1;
            codec->extradata[2] = ch == 1 ? 0x04 : 0x03;  // front centre, or front left + right
            // FFmpeg's warnings go straight to stderr from inside the decode call: "Could not update
            // timestamps for skipped samples" came about 1,700 times a minute in free roam, and each
            // synchronous write stalled the decoder (packets "took" 20-45 ms; the mixer then waited on
            // the XMA lock and dropped frames). Errors only, unless NFSC_FFMPEG_LOG=verbose.
            static std::once_flag logLevel;
            std::call_once(logLevel, [] {
                const char* e = std::getenv("NFSC_FFMPEG_LOG");
                av_log_set_level(e && std::string(e) == "verbose" ? AV_LOG_VERBOSE : AV_LOG_ERROR);
            });
            if (avcodec_open2(codec, xma2, nullptr) < 0) { failed = true; close(); return false; }
            packet = av_packet_alloc();
            frame = av_frame_alloc();
            return true;
        }
        void decode(const uint8_t* data)
        {
            if (!codec) return;
            if (av_new_packet(packet, 2048) < 0) return;
            std::memcpy(packet->data, data, 2048);
            int sent = avcodec_send_packet(codec, packet);
            av_packet_unref(packet);
            if (sent < 0) return;
            while (avcodec_receive_frame(codec, frame) == 0)
            {
                int n = frame->nb_samples, ch = std::min(channels, frame->ch_layout.nb_channels);
                size_t at = pending.size();
                pending.resize(at + size_t(n) * channels * 2);
                for (int i = 0; i < n; i++)
                    for (int c = 0; c < channels; c++)
                    {
                        float v = 0;
                        if (c < ch)
                        {
                            if (frame->format == AV_SAMPLE_FMT_FLTP) v = reinterpret_cast<const float*>(frame->data[c])[i];
                            else if (frame->format == AV_SAMPLE_FMT_FLT) v = reinterpret_cast<const float*>(frame->data[0])[i * ch + c];
                        }
                        int16_t q = int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
                        pending[at++] = uint8_t(uint16_t(q) >> 8);
                        pending[at++] = uint8_t(q);
                    }
                av_frame_unref(frame);
            }
        }
    };
#endif
    struct XmaState
    {
        bool enabled = false; uint32_t packetsConsumed = 0, blocksFromPacket = 0; int32_t packetBlocks = -1;
        uint32_t starvedSteps = 0;  // decoder steps in a row with no input and room in the output ring
#ifdef NFSC_HAVE_FFMPEG
        std::shared_ptr<XmaDecoder> decoder;
        // When the decoder last decoded a packet. FFmpeg's XMA2 decoder is ~6 MB, and the game keeps
        // 256 contexts alive, so decoders of contexts that have gone quiet are freed (see xmaThread).
        std::chrono::steady_clock::time_point lastDecode{};
#endif
    };

    uint32_t packetBlocks(uint32_t c, uint32_t d1, bool second, uint32_t packet)
    {
        uint32_t input = guest::load32(c + (second ? 24 : 20));
        if (!input) return 0;
        uint8_t header = guest::base()[gpu::TranslatePhysical(input + packet * 2048)];
        uint32_t channels = field(d1, 29, 1) ? 2 : 1;
        return uint32_t(header >> 2) * 4 * channels;
    }
    std::mutex gXmaLock;
    std::map<uint32_t, XmaState> gXma;  // by context address

    // Game-side XMA calls take gXmaLock through this, so the decoder thread (which re-takes the lock for
    // each of ~250 contexts in a row) steps aside while one waits: std::mutex is not fair, and a game
    // thread could otherwise lose every handoff for 300 ms (while holding the game's audio lock).
    std::atomic<int> gXmaImportWaiters{ 0 };
    // Longest time gXmaLock was held, by holder kind (logged with the xma report).
    std::atomic<uint64_t> gXmaHoldImportUs{ 0 }, gXmaHoldSweepUs{ 0 };
    inline void noteMax(std::atomic<uint64_t>& m, uint64_t v) { if (v > m.load(std::memory_order_relaxed)) m.store(v, std::memory_order_relaxed); }
    // Longest time one step spent in FFmpeg and in writing to guest memory (per 10 s report).
    std::atomic<uint64_t> gXmaFfmpegUs{ 0 }, gXmaCopyUs{ 0 };

    // Which game call held the lock longest, and which waited longest for it (both per 10 s report).
    std::atomic<const char*> gXmaHoldImportWho{ "" }, gXmaWaitImportWho{ "" };
    std::atomic<uint64_t> gXmaWaitImportUs{ 0 };

    struct XmaImportLock
    {
        const char* who;
        std::chrono::steady_clock::time_point asked;
        std::unique_lock<std::mutex> lock;
        std::chrono::steady_clock::time_point held;
        explicit XmaImportLock(const char* name = "?")
            : who(name), asked(std::chrono::steady_clock::now()), lock((gXmaImportWaiters++, gXmaLock)),
              held(std::chrono::steady_clock::now())
        {
            gXmaImportWaiters--;
            uint64_t waited = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(held - asked).count());
            if (waited > gXmaWaitImportUs) { gXmaWaitImportUs = waited; gXmaWaitImportWho = who; }
        }
        ~XmaImportLock()
        {
            uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - held).count());
            if (us > gXmaHoldImportUs) { gXmaHoldImportUs = us; gXmaHoldImportWho = who; }
        }
    };

    // The game's audio thread polls the XMA query imports in a tight loop while it waits for the decoder
    // (1.4 million calls of each per 10 s in the race). xmaThread bumps gXmaStep after every step; a
    // thread that keeps getting the same answer from a query waits for the next step instead of spinning.
    std::mutex gXmaStepLock;
    std::condition_variable gXmaStepCv;
    std::atomic<uint64_t> gXmaStep{ 0 };

    bool xmaPollDecode(uint32_t context);

    template<int Query> uint64_t xmaPoll(uint32_t context, uint64_t value)
    {
        thread_local uint32_t lastContext[8] = {}, same = 0;
        thread_local uint64_t lastValue[8] = {};
        if (lastContext[Query] == context && lastValue[Query] == value) same++;
        else same = 0;
        lastContext[Query] = context;
        lastValue[Query] = value;
        thread_local uint32_t waitsInRow = 0, waitCtx = 0;
        if (same >= 16)
        {
            if (waitCtx != context) { waitCtx = context; waitsInRow = 0; }
            if (++waitsInRow == 8)
            {
                // A long wait on one context: log its state, to see what the caller waits for.
                static std::atomic<int> logged{ 0 };
                if (logged++ < 30)
                {
                    uint32_t c = context;
                    bool enabled = false, ready = false;
                    { std::lock_guard l(gXmaLock); auto it = gXma.find(c); if (it != gXma.end()) { enabled = it->second.enabled;
#ifdef NFSC_HAVE_FFMPEG
                      ready = it->second.decoder && it->second.decoder->codec;
#endif
                    } }
                    nfsc::log("xma: long poll on %08X (query %d, value %llu): d0=%08X d1=%08X in0=%08X in1=%08X d8=%08X d9=%08X out=%08X enabled=%d decoder=%d",
                        c, Query, (unsigned long long)value, guest::load32(c), guest::load32(c + 4), guest::load32(c + 20), guest::load32(c + 24),
                        guest::load32(c + 32), guest::load32(c + 36), guest::load32(c + 28), int(enabled), int(ready));
                }
            }
            // Wait a little for the decoder to step; the caller reads the context again next time. The
            // caller is often XAudio's mixer, which has 5.3 ms per frame, so the wait is kept short
            // (NFSC_XMA_POLL_WAIT_US, default 250; it was 2000, and the mixer then missed frames).
            // The caller waits on this context (a starting voice waits for its first decoded blocks):
            // decode it here rather than wait for the decoder thread (30-40 ms mixer passes otherwise).
            // NFSC_XMA_POLL_DECODE=0 turns this off.
            static const bool pollDecode = [] { const char* e = std::getenv("NFSC_XMA_POLL_DECODE"); return !e || std::atoi(e) != 0; }();
            if (pollDecode && xmaPollDecode(context)) { same = 0; return value; }
            static const int waitUs = [] { const char* e = std::getenv("NFSC_XMA_POLL_WAIT_US"); return e ? std::atoi(e) : 250; }();
            uint64_t step = gXmaStep.load();
            std::unique_lock lock(gXmaStepLock);
            gXmaStepCv.wait_for(lock, std::chrono::microseconds(waitUs), [&] { return gXmaStep.load() != step; });
            same = 0;
        }
        return value;
    }

#ifdef NFSC_HAVE_FFMPEG
    bool xmaDecodeReal(uint32_t c, XmaState& st)
    {
        uint32_t d0 = guest::load32(c), d1 = guest::load32(c + 4), d4 = guest::load32(c + 16);
        static const int kRates[4] = { 24000, 32000, 44100, 48000 };
        int channels = field(d1, 29, 1) ? 2 : 1, rate = kRates[field(d1, 27, 2)];
        static const bool silence = std::getenv("NFSC_XMA_SILENCE") != nullptr;
        if (silence) return false;
        if (!st.decoder) st.decoder = std::make_shared<XmaDecoder>();
        XmaDecoder& dec = *st.decoder;
        if (dec.failed) return false;
        if (!dec.codec || dec.channels != channels || dec.rate != rate)
        {
            auto t0 = std::chrono::steady_clock::now();
            if (!dec.open(channels, rate))
            {
                log("xma: FFmpeg's XMA2 decoder could not be opened; using silence");
                return false;
            }
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            static int slowOpens = 0;
            if (ms > 2 && slowOpens++ < 20) log("xma: opening a decoder took %.1f ms", ms);
            st.lastDecode = std::chrono::steady_clock::now();
        }
        if (!field(d1, 31, 1)) return true;  // output ring full: the decoder waits, as the hardware does
        uint32_t blocks = field(d0, 22, 5);
        if (!blocks) blocks = 32;
        uint32_t write = field(d0, 27, 5) % blocks, read = guest::load32(c + 36) & 31;
        uint32_t out = guest::load32(c + 28);
        uint32_t freeBlocks = (read + blocks - write) % blocks;
        if (!freeBlocks) freeBlocks = blocks;
        for (int guard = 0; guard < 256 && freeBlocks; guard++)
        {
            // Queued PCM into the output ring, a 256-byte block at a time.
            auto copyStart = std::chrono::steady_clock::now();
            struct CopyTimer
            {
                std::chrono::steady_clock::time_point t;
                ~CopyTimer() { noteMax(gXmaCopyUs, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count())); }
            } copyTimer{ copyStart };
            while (freeBlocks && dec.pending.size() - dec.pendingPos >= 256)
            {
                if (out) std::memcpy(guest::base() + gpu::TranslatePhysical(out + write * 256), dec.pending.data() + dec.pendingPos, 256);
                dec.pendingPos += 256;
                write = (write + 1) % blocks;
                freeBlocks--;
            }
            if (dec.pendingPos > 65536)
            {
                dec.pending.erase(dec.pending.begin(), dec.pending.begin() + std::ptrdiff_t(dec.pendingPos));
                dec.pendingPos = 0;
            }
            if (!freeBlocks) break;
            // Decode the next input packet.
            uint32_t current = field(d4, 31, 1);
            bool currentValid = current ? field(d0, 21, 1) : field(d0, 20, 1);
            if (!currentValid)
            {
                bool otherValid = current ? field(d0, 20, 1) : field(d0, 21, 1);
                if (!otherValid)
                {
                    // Out of input. The game's mixer can be waiting for samples that the hardware would
                    // still have produced from what it was given (the tail of a frame that FFmpeg keeps,
                    // or a partial block), and then it spins forever and never asks for more data. After
                    // ~20 ms without input, emit what is left padded with silence, then silent blocks.
                    if (++st.starvedSteps < 10) break;
                    if (dec.pending.size() > dec.pendingPos) dec.pending.resize(dec.pendingPos + 256, 0);
                    else
                    {
                        if (out) std::memset(guest::base() + gpu::TranslatePhysical(out + write * 256), 0, 256);
                        write = (write + 1) % blocks;
                        freeBlocks--;
                    }
                    if (st.starvedSteps == 10)
                    {
                        static int logged = 0;
                        if (logged++ < 20) log("xma: context 0x%08X starved of input; padding its output with silence", c);
                    }
                    if (dec.pending.size() > dec.pendingPos) continue;
                    break;
                }
                current ^= 1;
                d4 = withField(d4, 31, 1, current);
                st.packetsConsumed = 0;
            }
            st.starvedSteps = 0;
            uint32_t packets = current ? field(d1, 0, 12) : field(d0, 0, 12);
            uint32_t input = guest::load32(c + (current ? 24 : 20));
            if (input && st.packetsConsumed < packets)
            {
                auto t0 = std::chrono::steady_clock::now();
                dec.decode(guest::base() + gpu::TranslatePhysical(input + st.packetsConsumed * 2048));
                noteMax(gXmaFfmpegUs, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()));
                st.lastDecode = std::chrono::steady_clock::now();
            }
            if (++st.packetsConsumed >= std::max<uint32_t>(packets, 1))
            {
                d0 = withField(d0, current ? 21 : 20, 1, 0);  // buffer consumed
                current ^= 1;
                d4 = withField(d4, 31, 1, current);
                st.packetsConsumed = 0;
                guest::store32(c + 8, withField(guest::load32(c + 8), 0, 26, 32));
            }
        }
        if (!freeBlocks) d1 = withField(guest::load32(c + 4), 31, 1, 0), guest::store32(c + 4, d1);  // ring full
        d0 = withField(d0, 27, 5, write);
        guest::store32(c, d0);
        guest::store32(c + 16, d4);
        return true;
    }
#endif

    void xmaDecodeStep(uint32_t c, XmaState& st)
    {
#ifdef NFSC_HAVE_FFMPEG
        if (xmaDecodeReal(c, st)) return;
#endif
        uint32_t d0 = guest::load32(c), d1 = guest::load32(c + 4), d4 = guest::load32(c + 16);
        uint32_t blocks = field(d0, 22, 5);
        if (!blocks) blocks = 32;
        uint32_t write = field(d0, 27, 5) % blocks, read = guest::load32(c + 36) & 31;
        uint32_t out = guest::load32(c + 28);
        // Like the hardware (and Xenia), the decoder fills the output ring completely: write == read
        // with the buffer valid means empty, and once the ring is full the decoder clears the valid
        // bit. The game's mixer reads "write == its position and not valid" as a full buffer, and sets
        // the buffer valid again after moving the read offset.
        uint32_t freeBlocks = (read + blocks - write) % blocks;
        if (!freeBlocks) freeBlocks = blocks;
        // The stand-in's block counts are only estimates, so a voice can end with its output ring
        // full and input left over, which the game's mixer never drains. With the ring full, input
        // keeps being consumed at a few times real time (output discarded) so streams still finish.
        bool discarding = false;
        if (!field(d1, 31, 1)) { discarding = true; freeBlocks = 4; }
        for (; freeBlocks; freeBlocks--)
        {
            uint32_t current = field(d4, 31, 1);
            bool valid0 = field(d0, 20, 1), valid1 = field(d0, 21, 1);
            bool currentValid = current ? valid1 : valid0;
            if (!currentValid)
            {
                if (!(current ? valid0 : valid1)) break;  // nothing to decode
                current ^= 1;
                d4 = withField(d4, 31, 1, current);
                st.packetsConsumed = 0;
                st.blocksFromPacket = 0;
                st.packetBlocks = -1;
            }
            uint32_t packets = current ? field(d1, 0, 12) : field(d0, 0, 12);
            if (st.packetBlocks < 0) st.packetBlocks = int32_t(packetBlocks(c, d1, current, st.packetsConsumed));
            if (st.blocksFromPacket >= uint32_t(st.packetBlocks))
            {
                st.blocksFromPacket = 0;
                st.packetBlocks = -1;
                freeBlocks++;  // no block written this round
                if (++st.packetsConsumed >= std::max<uint32_t>(packets, 1))
                {
                    d0 = withField(d0, current ? 21 : 20, 1, 0);  // buffer consumed
                    current ^= 1;
                    d4 = withField(d4, 31, 1, current);
                    st.packetsConsumed = 0;
                    guest::store32(c + 8, withField(guest::load32(c + 8), 0, 26, 32));  // read offset: past the next header
                }
                continue;
            }
            st.blocksFromPacket++;
            if (discarding) continue;
            // One 256-byte block of silence.
            if (out) std::memset(guest::base() + gpu::TranslatePhysical(out + write * 256), 0, 256);
            write = (write + 1) % blocks;
        }
        if (!freeBlocks && !discarding) guest::store32(c + 4, withField(guest::load32(c + 4), 31, 1, 0));  // ring full
        d0 = withField(d0, 27, 5, write);
        guest::store32(c, d0);
        guest::store32(c + 16, d4);
    }

    bool xmaPollDecode(uint32_t context)
    {
#ifdef NFSC_HAVE_FFMPEG
        XmaImportLock lock("poll decode");
        auto it = gXma.find(context);
        if (it == gXma.end() || !it->second.enabled || !it->second.decoder || !it->second.decoder->codec) return false;
        uint32_t before = guest::load32(context);
        xmaDecodeStep(context, it->second);
        return guest::load32(context) != before;
#else
        return false;
#endif
    }

    void xmaThread()
    {
            nfsc::kernel::NameHostThread(L"xma-decoder");
        auto lastReport = std::chrono::steady_clock::now();
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            // Lock per context, not for the whole pass: a pass over ~250 contexts held the lock for up
            // to 300 ms, so the game's audio thread waited that long in XMADisableContext while holding
            // its own audio lock, and the main loop waited on that lock (the race hitches).
            std::vector<uint32_t> enabled;
            {
                std::lock_guard lock(gXmaLock);
                for (auto& [c, st] : gXma)
                    if (st.enabled) enabled.push_back(c);
            }
            static double longestStepMs = 0, longestPassMs = 0;
            auto passStart = std::chrono::steady_clock::now();
            for (uint32_t c : enabled)
            {
                while (gXmaImportWaiters.load(std::memory_order_relaxed) > 0) std::this_thread::yield();
                std::lock_guard lock(gXmaLock);
                auto it = gXma.find(c);
                auto t0 = std::chrono::steady_clock::now();
                if (it != gXma.end() && it->second.enabled) xmaDecodeStep(c, it->second);
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (ms > longestStepMs) longestStepMs = ms;
            }
            {
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - passStart).count();
                if (ms > longestPassMs) longestPassMs = ms;
            }
#ifdef NFSC_HAVE_FFMPEG
            // Decoders the sweep retires: declared before the lock, so they're destroyed after it's
            // released. Freeing them under the lock held it for 250-450 ms (game XMA calls waited).
            std::vector<std::shared_ptr<XmaDecoder>> retired;
#endif
            // Report lines, logged when this iteration ends (after the lock below is released).
            struct DeferredLog
            {
                std::vector<std::string> lines;
                ~DeferredLog() { for (auto& l : lines) log("%s", l.c_str()); }
            } deferred;
            auto& reportLines = deferred.lines;
            std::lock_guard lock(gXmaLock);  // for the decoder sweep and the report below
            struct SweepTimer
            {
                std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
                ~SweepTimer() { noteMax(gXmaHoldSweepUs, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count())); }
            } sweepTimer;
            {
                std::lock_guard stepLock(gXmaStepLock);
                gXmaStep++;
            }
            gXmaStepCv.notify_all();
#ifdef NFSC_HAVE_FFMPEG
            // Free the decoders of contexts that have decoded nothing for 10 s (a finished or paused
            // sound). One that starts again reopens its decoder at the next packet.
            static auto lastSweep = std::chrono::steady_clock::now();
            auto now = std::chrono::steady_clock::now();
            if (now - lastSweep > std::chrono::seconds(1))
            {
                lastSweep = now;
                size_t live = 0, freed = 0;
                for (auto& [c, st] : gXma)
                {
                    if (!st.decoder) continue;
                    if (now - st.lastDecode > std::chrono::seconds(10)) { retired.push_back(std::move(st.decoder)); freed++; }
                    else live++;
                }
                static size_t peak = 0;
                if (live > peak) { peak = live; log("xma: %zu live decoders (new peak)", live); }
                (void)freed;
            }
#endif
            if (std::chrono::steady_clock::now() - lastReport > std::chrono::seconds(10))
            {
                lastReport = std::chrono::steady_clock::now();
                // Format under the lock, log after releasing it: a log line can block for tens of ms
                // (stderr is a pipe), and nine of them under the lock held it 250-450 ms.
                int shown = 0;
                for (auto& [c, st] : gXma)
                {
                    if (shown++ >= 8) break;
                    uint32_t d0 = guest::load32(c), d1 = guest::load32(c + 4);
                    char line[256];
                    std::snprintf(line, sizeof line, "xma: context 0x%08X %s: in0 %s (%u packets @0x%08X), in1 %s (%u), out %s %u blocks @0x%08X, write %u read %u",
                        c, st.enabled ? "enabled" : "disabled", field(d0, 20, 1) ? "valid" : "empty", field(d0, 0, 12),
                        guest::load32(c + 20), field(d0, 21, 1) ? "valid" : "empty", field(d1, 0, 12),
                        field(d1, 31, 1) ? "valid" : "not valid", field(d0, 22, 5), guest::load32(c + 28),
                        field(d0, 27, 5), guest::load32(c + 36) & 31);
                    reportLines.push_back(line);
                }
                char line[512];
                std::snprintf(line, sizeof line, "xma: %zu contexts; longest decode pass %.1f ms, longest single-context step %.1f ms; lock held longest by a game call %.1f ms (%s), by the sweep %.1f ms; longest game wait for it %.1f ms (%s); longest FFmpeg packet %.1f ms, longest output copy %.1f ms",
                    gXma.size(), longestPassMs, longestStepMs, gXmaHoldImportUs.exchange(0) / 1000.0, gXmaHoldImportWho.exchange(""),
                    gXmaHoldSweepUs.exchange(0) / 1000.0, gXmaWaitImportUs.exchange(0) / 1000.0, gXmaWaitImportWho.exchange(""),
                    gXmaFfmpegUs.exchange(0) / 1000.0, gXmaCopyUs.exchange(0) / 1000.0);
                reportLines.push_back(line);
                longestStepMs = longestPassMs = 0;
            }
        }
    }

    void startXma()
    {
        static std::once_flag once;
        std::call_once(once, [] { std::thread(xmaThread).detach(); });
    }

    template<class F> void editContext(uint32_t c, F&& f, const char* who = "edit")
    {
        XmaImportLock lock(who);
        f();
    }
}

// DWORD XMACreateContext(XMA_CONTEXT** Context)
PPC_FUNC(__imp__XMACreateContext)
{
    NFSC_IMPORT_CALL(XMACreateContext);
    static int logged = 0;
    if (logged++ < 4) log("xma: XMACreateContext called");
    guest::setBase(base);
    uint32_t context = kernel::AllocateObject(kXmaContextSize);
    std::memset(base + context, 0, kXmaContextSize);
    {
        XmaImportLock lock("XMACreateContext");
        gXma[context] = XmaState{};
    }
    startXma();
    guest::store32(ctx.r3.u32, context);
    ctx.r3.u64 = 0;
}

// DWORD XMAInitializeContext(XMA_CONTEXT* Context, XMA_CONTEXT_INIT* Init)
// Init: input 0 address and packet count, input 1 address and count, input read offset, output address,
// output block count, work buffer, subframe decode count, channel count, sample rate, loop data.
PPC_FUNC(__imp__XMAInitializeContext)
{
    NFSC_IMPORT_CALL(XMAInitializeContext);
    uint32_t c = ctx.r3.u32, init = ctx.r4.u32;
    editContext(c, [&] {
#ifdef NFSC_HAVE_FFMPEG
        gXma[c].decoder.reset();  // a new stream: start decoding afresh
#endif
        gXma[c].packetsConsumed = 0;
        std::memset(base + c, 0, kXmaContextSize);
        auto in = [&](int i) { return guest::load32(init + i * 4); };
        uint32_t d0 = withField(0, 0, 12, in(1));
        d0 = withField(d0, 22, 5, in(6));
        uint32_t d1 = withField(0, 0, 12, in(3));
        d1 = withField(d1, 20, 4, in(8));
        d1 = withField(d1, 27, 2, in(10));
        d1 = withField(d1, 29, 1, in(9) > 1 ? 1 : 0);
        guest::store32(c + 0, d0);
        guest::store32(c + 4, d1);
        guest::store32(c + 8, in(4) & 0x3FFFFFF);
        guest::store32(c + 20, in(0) & 0x1FFFFFFF);
        guest::store32(c + 24, in(2) & 0x1FFFFFFF);
        guest::store32(c + 28, in(5) & 0x1FFFFFFF);
        guest::store32(c + 32, in(7) & 0x1FFFFFFF);
        gXma[c] = XmaState{};
    });
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XMAReleaseContext)
{
    NFSC_IMPORT_CALL(XMAReleaseContext);
    XmaImportLock lock("XMAReleaseContext");
    gXma.erase(ctx.r3.u32);
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__XMAEnableContext) { NFSC_IMPORT_CALL(XMAEnableContext); editContext(ctx.r3.u32, [&] { gXma[ctx.r3.u32].enabled = true; }); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMADisableContext) { NFSC_IMPORT_CALL(XMADisableContext); editContext(ctx.r3.u32, [&] { gXma[ctx.r3.u32].enabled = false; }); ctx.r3.u64 = 0; }

// XMASetInputBuffer0/1(context, buffer, packetCount)
PPC_FUNC(__imp__XMASetInputBuffer0)
{
    NFSC_IMPORT_CALL(XMASetInputBuffer0);
    uint32_t c = ctx.r3.u32;
    editContext(c, [&] {
        guest::store32(c + 20, ctx.r4.u32 & 0x1FFFFFFF);
        guest::store32(c, withField(guest::load32(c), 0, 12, ctx.r5.u32));
    });
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__XMASetInputBuffer1)
{
    NFSC_IMPORT_CALL(XMASetInputBuffer1);
    uint32_t c = ctx.r3.u32;
    editContext(c, [&] {
        guest::store32(c + 24, ctx.r4.u32 & 0x1FFFFFFF);
        guest::store32(c + 4, withField(guest::load32(c + 4), 0, 12, ctx.r5.u32));
    });
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__XMASetInputBuffer0Valid) { NFSC_IMPORT_CALL(XMASetInputBuffer0Valid); uint32_t c = ctx.r3.u32; editContext(c, [&] { guest::store32(c, withField(guest::load32(c), 20, 1, 1)); }); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetInputBuffer1Valid) { NFSC_IMPORT_CALL(XMASetInputBuffer1Valid); uint32_t c = ctx.r3.u32; editContext(c, [&] { guest::store32(c, withField(guest::load32(c), 21, 1, 1)); }); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetOutputBufferValid) { NFSC_IMPORT_CALL(XMASetOutputBufferValid); uint32_t c = ctx.r3.u32; editContext(c, [&] { guest::store32(c + 4, withField(guest::load32(c + 4), 31, 1, 1)); }); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetOutputBufferReadOffset)
{
    NFSC_IMPORT_CALL(XMASetOutputBufferReadOffset);
    uint32_t c = ctx.r3.u32;
    editContext(c, [&] { guest::store32(c + 36, withField(guest::load32(c + 36), 0, 5, ctx.r4.u32)); });
    ctx.r3.u64 = 0;
}
namespace
{
    // The game's mixer holds its audio lock and loops on "is this input buffer still in use?" until the
    // XMA hardware has consumed it, then submits the next data. Real hardware consumes it at once; our
    // decoder thread only steps every 2 ms over ~250 contexts, so the mixer held the lock for up to 1-2 s
    // and the main loop waited on it (the race hitches). While the buffer is still valid, step that
    // context's decoder right here.
    uint32_t xmaInputValidNow(uint32_t context, int bit)
    {
        uint32_t valid = field(guest::load32(context), bit, 1);
        if (!valid) return 0;
#ifdef NFSC_HAVE_FFMPEG
        // Decode on the caller's thread only when the voice is about to run dry: the caller is usually
        // XAudio's mixer, and decoding here cost it about 0.5 s per 10 s in races, in bursts that made it
        // miss frames. With a third of the output ring still decoded, the decoder thread gets to it in
        // time (its pass is under 16 ms). NFSC_XMA_SYNC_DECODE=always restores the old behaviour.
        static const bool always = [] { const char* e = std::getenv("NFSC_XMA_SYNC_DECODE"); return e && std::string(e) == "always"; }();
        // The mixer also loops on this while it waits for an input buffer to be used up (about 200
        // polls, 30-40 ms in free roam, which made it miss audio frames). After NFSC_XMA_SYNC_AFTER
        // (default 8) "still valid" answers in a row for one context, decode that context here anyway.
        static const int syncAfter = [] { const char* e = std::getenv("NFSC_XMA_SYNC_AFTER"); return e ? std::atoi(e) : 8; }();
        thread_local uint32_t waitContext = 0;
        thread_local int waitPolls = 0;
        if (waitContext == context) waitPolls++;
        else { waitContext = context; waitPolls = 1; }
        bool waiting = syncAfter > 0 && waitPolls >= syncAfter;
        if (!always && !waiting)
        {
            uint32_t d0 = guest::load32(context);
            uint32_t blocks = field(d0, 22, 5);
            if (!blocks) blocks = 32;
            uint32_t write = field(d0, 27, 5) % blocks, read = guest::load32(context + 36) & 31;
            uint32_t decoded = (write + blocks - read) % blocks;
            if (decoded >= std::max<uint32_t>(2, blocks / 3)) return valid;
        }
        XmaImportLock lock("sync decode");
        auto it = gXma.find(context);
        // Not when the decoder has to be opened (or reopened) first: that is slow, and it would happen
        // on the mixer's thread with the lock held (10-25 ms holds in free roam). xmaThread opens it.
        bool ready = it != gXma.end() && it->second.decoder && it->second.decoder->codec;
        if (!always && !ready) return valid;
        if (it != gXma.end() && it->second.enabled)
        {
            xmaDecodeStep(context, it->second);
            valid = field(guest::load32(context), bit, 1);
        }
#endif
        return valid;
    }
}

PPC_FUNC(__imp__XMAIsInputBuffer0Valid) { NFSC_IMPORT_CALL(XMAIsInputBuffer0Valid); guest::setBase(base); ctx.r3.u64 = xmaPoll<0>(ctx.r3.u32, xmaInputValidNow(ctx.r3.u32, 20)); }
PPC_FUNC(__imp__XMAIsInputBuffer1Valid) { NFSC_IMPORT_CALL(XMAIsInputBuffer1Valid); guest::setBase(base); ctx.r3.u64 = xmaPoll<1>(ctx.r3.u32, xmaInputValidNow(ctx.r3.u32, 21)); }
PPC_FUNC(__imp__XMAIsOutputBufferValid) { NFSC_IMPORT_CALL(XMAIsOutputBufferValid); ctx.r3.u64 = xmaPoll<2>(ctx.r3.u32, field(guest::load32(ctx.r3.u32 + 4), 31, 1)); }
PPC_FUNC(__imp__XMAGetOutputBufferReadOffset) { NFSC_IMPORT_CALL(XMAGetOutputBufferReadOffset); ctx.r3.u64 = xmaPoll<3>(ctx.r3.u32, guest::load32(ctx.r3.u32 + 36) & 31); }
PPC_FUNC(__imp__XMAGetOutputBufferWriteOffset) { NFSC_IMPORT_CALL(XMAGetOutputBufferWriteOffset); ctx.r3.u64 = xmaPoll<4>(ctx.r3.u32, field(guest::load32(ctx.r3.u32), 27, 5)); }

namespace
{
    // The console's audio hardware asks for a new frame of 256 samples at 48 kHz (187.5 times a
    // second) by calling the client's callback. The game's audio engine paces itself on those calls,
    // so they have to happen even though the frames it submits are thrown away for now.
    std::atomic<uint32_t> gAudioCallback{0}, gAudioCallbackArg{0};
    std::atomic<uint64_t> gAudioCallbacks{0};

    void audioThread()
    {
        static PPCContext ctx;
        kernel::GuestThread thread = kernel::SetupThread(ctx, 0x10000);
        kernel::BindCurrentThread(thread, &ctx);
        kernel::SetGuestThreadPriority(thread.kthread, 15);  // the console calls this from an interrupt
        uint8_t* base = guest::base();
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        const auto period = std::chrono::microseconds(5333);  // 256 / 48000 s
        for (;;)
        {
            next += period;
            std::this_thread::sleep_until(next);
            if (clock::now() - next > std::chrono::milliseconds(100))
                next = clock::now();  // fell far behind (e.g. a breakpoint): don't try to catch up
            uint32_t address = gAudioCallback.load();
            if (!address) continue;
            PPCFunc* callback = PPC_LOOKUP_FUNC(base, address);
            if (!callback)
            {
                static bool warned = false;
                if (!warned) { warned = true; log("audio: no recompiled function at callback 0x%08X", address); }
                continue;
            }
            if (gAudioCallbacks == 0)
                log("audio: calling the frame callback for the first time");
            ctx.r3.u64 = gAudioCallbackArg;
            callback(ctx, base);
            if (++gAudioCallbacks == 1)
                log("audio: first frame callback done");
        }
    }
}

// DWORD XAudioRegisterRenderDriverClient(XAUDIO_CALLBACK* Callback, XAUDIO_DRIVER** Driver)
// XAUDIO_CALLBACK: { function, argument }.
PPC_FUNC(__imp__XAudioRegisterRenderDriverClient)
{
    NFSC_IMPORT_CALL(XAudioRegisterRenderDriverClient);
    guest::setBase(base);
    static uint32_t driver = 0;
    if (!driver) driver = kernel::AllocateObject(0x20);
    guest::store32(ctx.r4.u32, driver);
    gAudioCallbackArg = guest::load32(ctx.r3.u32 + 4);
    gAudioCallback = guest::load32(ctx.r3.u32);
    log("audio: render driver registered: callback 0x%08X, argument 0x%08X", gAudioCallback.load(), gAudioCallbackArg.load());
    static std::once_flag started;
    std::call_once(started, [] { std::thread(audioThread).detach(); });
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioUnregisterRenderDriverClient) { NFSC_IMPORT_CALL(XAudioUnregisterRenderDriverClient); gAudioCallback = 0; ctx.r3.u64 = 0; }
// DWORD XAudioSubmitRenderDriverFrame(XAUDIO_DRIVER* Driver, float* Samples): played by audio_out.cpp.
PPC_FUNC(__imp__XAudioSubmitRenderDriverFrame)
{
    NFSC_IMPORT_CALL(XAudioSubmitRenderDriverFrame);
    if (ctx.r4.u32) nfsc::audio::SubmitFrame(base + ctx.r4.u32);
    ctx.r3.u64 = 0;
}

// Volumes: full volume for every category, nothing changed.
PPC_FUNC(__imp__XAudioGetVoiceCategoryVolume)
{
    NFSC_IMPORT_CALL(XAudioGetVoiceCategoryVolume);
    guest::setBase(base);
    float one = 1.0f;
    uint32_t bits;
    std::memcpy(&bits, &one, 4);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, bits);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioGetVoiceCategoryVolumeChangeMask)
{
    NFSC_IMPORT_CALL(XAudioGetVoiceCategoryVolumeChangeMask);
    guest::setBase(base);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioQueryDriverPerformance)
{
    NFSC_IMPORT_CALL(XAudioQueryDriverPerformance);
    ctx.r3.u64 = 0;
}
