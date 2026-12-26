// The software reference renderer. See render.h.
//
// EDRAM is modelled as 2048 tiles of 80x16 32-bit samples; every render target is stored as 32 bits
// per pixel (RGBA8 or D24S8) whatever its real format, and multisampling is ignored. That is enough to
// get the front end on screen; a GPU backend will replace this later.
#include <cstdlib>
#include "render.h"

#include "interpreter.h"
#include "window.h"
#include "../kernel/gpu.h"
#include "../kernel/guest.h"
#include "../kernel/files.h"
#include "../log.h"

#include "xenia/gpu/registers.h"
#include "xenia/gpu/texture_address.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <functional>
#include <condition_variable>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <cstdio>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#undef small  // rpcndr.h's
#undef near
#undef far
#endif
#include <ctime>
#include <filesystem>

namespace nfsc::input { extern std::atomic<bool> gPhotoRequest; }

namespace
{
    // About when the process started (static initialization), for NFSC_SHOT_TIMES.
    const auto gProcessStart = std::chrono::steady_clock::now();
}

namespace nfsc::render
{
    using namespace xe::gpu;
    namespace xn = xe::gpu::xenos;

    namespace
    {
        // ---- State access ----
        uint32_t reg(uint32_t index) { return gpu::Register(index); }
        float regf(uint32_t index) { uint32_t v = reg(index); float f; std::memcpy(&f, &v, 4); return f; }
        template<class T> T regAs(uint32_t index) { T t; t.value = reg(index); return t; }

        uint8_t* physical(uint32_t address) { return guest::base() + gpu::TranslatePhysical(address); }

        uint32_t swapEndian(uint32_t v, uint32_t mode)
        {
            switch (mode & 3)
            {
            case 1: return ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF);
            case 2: return __builtin_bswap32(v);
            case 3: return (v << 16) | (v >> 16);
            default: return v;
            }
        }
        // A dword as the GPU sees it: the bytes in memory read little-endian, then endian-swapped.
        uint32_t loadGpu(const uint8_t* p, uint32_t endian) { uint32_t v; std::memcpy(&v, p, 4); return swapEndian(v, endian); }

        // ---- Shaders ----
        std::mutex gLock;
        std::unordered_map<uint64_t, std::shared_ptr<Program>> gPrograms;
        std::shared_ptr<Program> gVertexShader, gPixelShader;

        // NFSC_PIXEL_DEBUG=1: for the first pixel of each distinct shader pair, log the pixel shader's
        // inputs, every texture fetch (coordinates, texture, result) and its output.
        thread_local bool tDebugPixel = false;
        bool pixelDebugOn() { static bool on = [] { const char* v = std::getenv("NFSC_PIXEL_DEBUG"); return v && v[0] == '1'; }(); return on; }

        // ---- EDRAM ----
        constexpr uint32_t kTiles = 2048, kTileSamples = 80 * 16;
        std::vector<uint32_t> gEdram(kTiles * kTileSamples);
        // Colour as the shader wrote it (RGBA floats), alongside each EDRAM sample: render targets in
        // 10-bit, 16-bit and float formats keep their precision and range until they're resolved.
        std::vector<float> gEdramColor(size_t(kTiles) * kTileSamples * 4);
        float* colorOf(const uint32_t* sample) { return &gEdramColor[size_t(sample - gEdram.data()) * 4]; }

        // Clamping a colour to what a render target format can hold.
        void clampToFormat(uint32_t format, float* c)
        {
            switch (format)
            {
            case 3: case 12:  // 2_10_10_10_FLOAT: 7e3 colour, 2-bit alpha
                for (int i = 0; i < 3; i++) c[i] = std::clamp(c[i], 0.0f, 31.875f);
                c[3] = std::clamp(c[3], 0.0f, 1.0f);
                break;
            case 6: case 7:  // 16-bit float
                for (int i = 0; i < 4; i++) c[i] = std::clamp(c[i], -65504.0f, 65504.0f);
                break;
            case 4: case 5:  // 16-bit fixed: -32..32 on the 360
                for (int i = 0; i < 4; i++) c[i] = std::clamp(c[i], -32.0f, 32.0f);
                break;
            case 14: case 15: break;  // 32-bit float
            default:
                for (int i = 0; i < 4; i++) c[i] = std::clamp(c[i], 0.0f, 1.0f);
                break;
            }
        }

        uint16_t toHalf(float f)
        {
            uint32_t x; std::memcpy(&x, &f, 4);
            uint32_t sign = (x >> 16) & 0x8000;
            int32_t e = int32_t((x >> 23) & 0xFF) - 127 + 15;
            uint32_t m = x & 0x7FFFFF;
            if (e <= 0) return uint16_t(sign);
            if (e >= 31) return uint16_t(sign | 0x7BFF);
            return uint16_t(sign | (uint32_t(e) << 10) | (m >> 13));
        }
        float fromHalf(uint32_t h)
        {
            uint32_t s = (h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, x;
            if (e == 0) x = s;  // zero/denormals as zero
            else if (e == 31) x = s | 0x7F800000 | (m << 13);
            else x = s | ((e + 112) << 23) | (m << 13);
            float f; std::memcpy(&f, &x, 4); return f;
        }
        // Xenos 7e3 float (10 bits: 3 exponent, 7 mantissa), as in 2_10_10_10_FLOAT.
        float from7e3(uint32_t v)
        {
            uint32_t e = (v >> 7) & 7, m = v & 0x7F;
            if (e == 0) return float(m) / 128.0f / 4.0f;  // denormal: m * 2^-9
            return std::ldexp(1.0f + float(m) / 128.0f, int(e) - 3);
        }
        uint32_t to7e3(float f)
        {
            f = std::clamp(f, 0.0f, 31.875f);
            if (f < 0.25f) return uint32_t(std::lround(f * 512.0f)) & 0x7F;
            int e; float m = std::frexp(f, &e);  // f = m * 2^e, m in [0.5, 1)
            int exp = e - 1 + 3;
            uint32_t mant = uint32_t(std::lround((m * 2.0f - 1.0f) * 128.0f));
            if (mant >= 128) { mant = 0; exp++; }
            if (exp > 7) return 0x3FF;
            return (uint32_t(exp) << 7) | mant;
        }

        // A tile is 80x16 32-bit samples; 64-bit pixels take two samples, so a tile holds 40x16 of them.
        // With MSAA the hardware stores 2 (2x: vertically) or 4 (4x: 2x2) samples per pixel, so a surface
        // takes 2 or 4 times the EDRAM and surfaces sharing EDRAM overlap differently. Only sample 0 is
        // kept here, but at the hardware's position so that overlaps match.
        uint32_t* edramPixel(uint32_t baseTile, uint32_t pitch, int x, int y, bool wide = false, uint32_t msaa = 0)
        {
            if (msaa >= 1) { y *= 2; if (msaa >= 2) { x *= 2; pitch *= 2; } }
            uint32_t perTile = wide ? 40 : 80;
            uint32_t tilesPerRow = std::max<uint32_t>(1, (pitch + perTile - 1) / perTile);
            uint32_t tile = (baseTile + uint32_t(y / 16) * tilesPerRow + uint32_t(x) / perTile) % kTiles;
            return &gEdram[tile * kTileSamples + uint32_t(y % 16) * 80 + (uint32_t(x) % perTile) * (wide ? 2 : 1)];
        }
        // Render target formats with 64-bit pixels.
        bool isWideFormat(uint32_t f) { return f == 5 || f == 7 || f == 15; }  // 64bpp in EDRAM (format 12 is 32bpp, as in Xenia)

        // ---- Resolved images, for presenting (by guest physical address) ----
        struct Image { uint32_t width = 0, height = 0; std::vector<uint32_t> rgba; };  // 0xAABBGGRR per pixel
        std::map<uint32_t, Image> gResolved;
        std::atomic<uint64_t> gDrawsDone{0}, gResolves{0}, gPixels{0};
        // NFSC_CAPTURE_AT=<seconds>: for one frame after that time, log every resolve and save the
        // surface it wrote as nfsc-data/frames/cap_NN_<address>.bmp (to see each pass of a frame).
        std::atomic<int> gCaptureState{0};
        int gCaptureIndex = 0;
        uint64_t gCaptureLastDraws = 0;

#if defined(_WIN32)
    // A PNG through Windows' own encoder (WIC); rgba is 0xAABBGGRR. Returns false if it couldn't.
    bool writePng(const std::filesystem::path& path, const uint32_t* rgba, uint32_t width, uint32_t height)
    {
        HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool ok = false;
        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        std::vector<uint8_t> bgr(size_t(width) * height * 3);
        for (size_t i = 0; i < size_t(width) * height; i++)
        {
            uint32_t p = rgba[i];
            bgr[i * 3 + 0] = uint8_t(p >> 16);
            bgr[i * 3 + 1] = uint8_t(p >> 8);
            bgr[i * 3 + 2] = uint8_t(p);
        }
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(path.wstring().c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->SetSize(width, height)))
        {
            WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
            if (SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat24bppBGR &&
                SUCCEEDED(frame->WritePixels(height, width * 3, UINT(bgr.size()), bgr.data())) &&
                SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()))
                ok = true;
        }
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (stream) stream->Release();
        if (factory) factory->Release();
        if (SUCCEEDED(init)) CoUninitialize();
        if (!ok)
        {
            std::error_code ec;
            std::filesystem::remove(path, ec);  // a partly written file
        }
        return ok;
    }
#else
    bool writePng(const std::filesystem::path&, const uint32_t*, uint32_t, uint32_t) { return false; }
#endif

        // Writes 0xAABBGGRR pixels as a 24-bit BMP.
    void writeBmp(const std::filesystem::path& path, const uint32_t* rgba, uint32_t w, uint32_t h, uint32_t stride)
        {
            std::ofstream f(path, std::ios::binary);
            uint32_t rowBytes = w * 3, padded = (rowBytes + 3) & ~3u, size = 54 + padded * h;
            uint8_t header[54] = { 'B', 'M' };
            auto put32 = [&](int at, uint32_t v) { std::memcpy(header + at, &v, 4); };
            put32(2, size); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h);
            header[26] = 1; header[28] = 24;
            f.write(reinterpret_cast<char*>(header), 54);
            std::vector<uint8_t> row(padded);
            for (int y = int(h) - 1; y >= 0; y--)
            {
                for (uint32_t x = 0; x < w; x++)
                {
                    uint32_t p = rgba[size_t(y) * stride + x];
                    row[x * 3 + 0] = (p >> 16) & 0xFF; row[x * 3 + 1] = (p >> 8) & 0xFF; row[x * 3 + 2] = p & 0xFF;
                }
                f.write(reinterpret_cast<char*>(row.data()), padded);
            }
        }

        // ---- Texture sampling ----
        struct Texel { float c[4]; };

        float unorm(uint32_t v, int bits) { return float(v) / float((1u << bits) - 1); }

        // Decodes one texel (or one DXT block's texel) into channels, channel 0 = lowest bits.
        bool decodeTexel(xn::TextureFormat format, const uint8_t* block, uint32_t endian, int sx, int sy, Texel& t)
        {
            switch (format)
            {
            case xn::TextureFormat::k_8_8_8_8:
            case xn::TextureFormat::k_8_8_8_8_A:
            {
                uint32_t v = loadGpu(block, endian);
                for (int i = 0; i < 4; i++) t.c[i] = unorm((v >> (8 * i)) & 0xFF, 8);
                return true;
            }
            case xn::TextureFormat::k_16_16_16_16_FLOAT:
            {
                uint32_t a = loadGpu(block, endian), b = loadGpu(block + 4, endian);
                t.c[0] = fromHalf(a & 0xFFFF); t.c[1] = fromHalf(a >> 16); t.c[2] = fromHalf(b & 0xFFFF); t.c[3] = fromHalf(b >> 16);
                return true;
            }
            case xn::TextureFormat::k_16_16_FLOAT:
            {
                uint32_t a = loadGpu(block, endian);
                t.c[0] = fromHalf(a & 0xFFFF); t.c[1] = fromHalf(a >> 16); t.c[2] = 0; t.c[3] = 1;
                return true;
            }
            case xn::TextureFormat::k_16_16_16_16:
            {
                uint32_t a = loadGpu(block, endian), b = loadGpu(block + 4, endian);
                t.c[0] = unorm(a & 0xFFFF, 16); t.c[1] = unorm(a >> 16, 16); t.c[2] = unorm(b & 0xFFFF, 16); t.c[3] = unorm(b >> 16, 16);
                return true;
            }
            case xn::TextureFormat::k_16_16:
            {
                uint32_t a = loadGpu(block, endian);
                t.c[0] = unorm(a & 0xFFFF, 16); t.c[1] = unorm(a >> 16, 16); t.c[2] = 0; t.c[3] = 1;
                return true;
            }
            case xn::TextureFormat::k_24_8:
            case xn::TextureFormat::k_24_8_FLOAT:
            {
                // A resolved depth buffer: depth in the upper 24 bits, stencil in the low 8.
                uint32_t v = loadGpu(block, endian);
                float z = float(v >> 8) / 16777215.0f;
                t.c[0] = t.c[1] = t.c[2] = z; t.c[3] = unorm(v & 0xFF, 8);
                return true;
            }
            case xn::TextureFormat::k_32_FLOAT:
            {
                uint32_t a = loadGpu(block, endian);
                std::memcpy(&t.c[0], &a, 4); t.c[1] = t.c[2] = 0; t.c[3] = 1;
                return true;
            }
            case xn::TextureFormat::k_2_10_10_10:
            {
                uint32_t v = loadGpu(block, endian);
                t.c[0] = unorm(v & 0x3FF, 10); t.c[1] = unorm((v >> 10) & 0x3FF, 10);
                t.c[2] = unorm((v >> 20) & 0x3FF, 10); t.c[3] = unorm(v >> 30, 2);
                return true;
            }
            case xn::TextureFormat::k_5_6_5:
            case xn::TextureFormat::k_1_5_5_5:
            case xn::TextureFormat::k_4_4_4_4:
            case xn::TextureFormat::k_8_8:
            case xn::TextureFormat::k_16:
            {
                uint32_t d = loadGpu(block - (uintptr_t(block) & 2), endian);
                uint32_t v = (uintptr_t(block) & 2) ? (d >> 16) : (d & 0xFFFF);
                if (format == xn::TextureFormat::k_5_6_5)
                { t.c[0] = unorm(v & 31, 5); t.c[1] = unorm((v >> 5) & 63, 6); t.c[2] = unorm(v >> 11, 5); t.c[3] = 1; }
                else if (format == xn::TextureFormat::k_1_5_5_5)
                { t.c[0] = unorm(v & 31, 5); t.c[1] = unorm((v >> 5) & 31, 5); t.c[2] = unorm((v >> 10) & 31, 5); t.c[3] = float(v >> 15); }
                else if (format == xn::TextureFormat::k_4_4_4_4)
                    for (int i = 0; i < 4; i++) t.c[i] = unorm((v >> (4 * i)) & 15, 4);
                else if (format == xn::TextureFormat::k_8_8)
                { t.c[0] = unorm(v & 0xFF, 8); t.c[1] = unorm(v >> 8, 8); t.c[2] = 0; t.c[3] = 1; }
                else
                { t.c[0] = unorm(v, 16); t.c[1] = t.c[2] = 0; t.c[3] = 1; }
                return true;
            }
            case xn::TextureFormat::k_8:
            case xn::TextureFormat::k_8_A:
            case xn::TextureFormat::k_8_B:
            {
                uint32_t d = loadGpu(block - (uintptr_t(block) & 3), endian);
                float v = unorm((d >> (8 * (uintptr_t(block) & 3))) & 0xFF, 8);
                t.c[0] = t.c[1] = t.c[2] = t.c[3] = v;
                return true;
            }
            case xn::TextureFormat::k_DXT1:
            case xn::TextureFormat::k_DXT2_3:
            case xn::TextureFormat::k_DXT4_5:
            {
                // Words as the GPU sees them (usually stored with 8-in-16 swapping).
                auto word16 = [&](int i) {
                    uint32_t d = loadGpu(block + (i & ~1) * 2, endian);
                    return (i & 1) ? (d >> 16) : (d & 0xFFFF);
                };
                int colorWord = format == xn::TextureFormat::k_DXT1 ? 0 : 4;
                uint32_t c0 = word16(colorWord), c1 = word16(colorWord + 1);
                uint32_t bits = word16(colorWord + 2) | (word16(colorWord + 3) << 16);
                auto rgb = [](uint32_t c, float* o) { o[0] = unorm(c >> 11, 5); o[1] = unorm((c >> 5) & 63, 6); o[2] = unorm(c & 31, 5); };
                float p[4][4];
                rgb(c0, p[0]); rgb(c1, p[1]);
                bool fourColor = c0 > c1 || format != xn::TextureFormat::k_DXT1;
                for (int i = 0; i < 3; i++)
                {
                    if (fourColor) { p[2][i] = (2 * p[0][i] + p[1][i]) / 3; p[3][i] = (p[0][i] + 2 * p[1][i]) / 3; }
                    else { p[2][i] = (p[0][i] + p[1][i]) / 2; p[3][i] = 0; }
                }
                p[0][3] = p[1][3] = p[2][3] = 1; p[3][3] = fourColor ? 1.0f : 0.0f;
                int index = (bits >> (2 * (sy * 4 + sx))) & 3;
                t.c[0] = p[index][0]; t.c[1] = p[index][1]; t.c[2] = p[index][2]; t.c[3] = p[index][3];
                if (format == xn::TextureFormat::k_DXT2_3)
                {
                    uint32_t a = word16(sy);
                    t.c[3] = unorm((a >> (4 * sx)) & 15, 4);
                }
                else if (format == xn::TextureFormat::k_DXT4_5)
                {
                    uint32_t a0 = word16(0) & 0xFF, a1 = word16(0) >> 8;
                    uint64_t abits = uint64_t(word16(1)) | (uint64_t(word16(2)) << 16) | (uint64_t(word16(3)) << 32);
                    int ai = int((abits >> (3 * (sy * 4 + sx))) & 7);
                    float fa0 = a0 / 255.0f, fa1 = a1 / 255.0f, a;
                    if (ai == 0) a = fa0; else if (ai == 1) a = fa1;
                    else if (a0 > a1) a = ((8 - ai) * fa0 + (ai - 1) * fa1) / 7;
                    else a = ai == 6 ? 0.0f : ai == 7 ? 1.0f : ((6 - ai) * fa0 + (ai - 1) * fa1) / 5;
                    t.c[3] = a;
                }
                return true;
            }
            case xn::TextureFormat::k_DXN:
            {
                // Two BC4 blocks (red, then green) of 8 bytes each.
                auto word16 = [&](int i) {
                    uint32_t d = loadGpu(block + (i & ~1) * 2, endian);
                    return (i & 1) ? (d >> 16) : (d & 0xFFFF);
                };
                for (int ch = 0; ch < 2; ch++)
                {
                    int w = ch * 4;
                    uint32_t a0 = word16(w) & 0xFF, a1 = word16(w) >> 8;
                    uint64_t bits = uint64_t(word16(w + 1)) | (uint64_t(word16(w + 2)) << 16) | (uint64_t(word16(w + 3)) << 32);
                    int ai = int((bits >> (3 * (sy * 4 + sx))) & 7);
                    float f0 = a0 / 255.0f, f1 = a1 / 255.0f, v;
                    if (ai == 0) v = f0; else if (ai == 1) v = f1;
                    else if (a0 > a1) v = ((8 - ai) * f0 + (ai - 1) * f1) / 7;
                    else v = ai == 6 ? 0.0f : ai == 7 ? 1.0f : ((6 - ai) * f0 + (ai - 1) * f1) / 5;
                    t.c[ch] = v;
                }
                t.c[2] = 0; t.c[3] = 1;
                return true;
            }
            default:
                return false;
            }
        }

        struct TextureInfo
        {
            xn::xe_gpu_texture_fetch_t fetch;
            uint32_t width, height, depth, blockWidth, bytesPerBlockLog2, pitchBlocks, base;
            uint32_t dimension, heightBlocksAligned;  // 0 1D, 1 2D, 2 3D, 3 cube
            bool compressed, tiled, ok;
        };

        void dumpTexture(const TextureInfo& t, uint32_t fetchIndex);
        TextureInfo textureInfo(uint32_t fetchIndex)
        {
            TextureInfo t{};
            uint32_t r = XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + fetchIndex * 6;
            uint32_t dwords[6];
            for (int i = 0; i < 6; i++) dwords[i] = reg(r + i);
            std::memcpy(&t.fetch, dwords, sizeof dwords);
            t.dimension = uint32_t(t.fetch.dimension);
            if (t.dimension == 2)  // 3D: the size fields are packed differently
            {
                t.width = t.fetch.size_3d.width + 1;
                t.height = t.fetch.size_3d.height + 1;
                t.depth = t.fetch.size_3d.depth + 1;
            }
            else
            {
                t.width = t.fetch.size_2d.width + 1;
                t.height = t.fetch.size_2d.height + 1;
                t.depth = t.dimension == 3 ? 6 : 1;
            }
            auto format = t.fetch.format;
            t.compressed = format == xn::TextureFormat::k_DXT1 || format == xn::TextureFormat::k_DXT2_3 ||
                           format == xn::TextureFormat::k_DXT4_5 || format == xn::TextureFormat::k_DXN;
            t.blockWidth = t.compressed ? 4 : 1;
            switch (format)
            {
            case xn::TextureFormat::k_8: case xn::TextureFormat::k_8_A: case xn::TextureFormat::k_8_B: t.bytesPerBlockLog2 = 0; break;
            case xn::TextureFormat::k_5_6_5: case xn::TextureFormat::k_1_5_5_5: case xn::TextureFormat::k_4_4_4_4:
            case xn::TextureFormat::k_8_8: case xn::TextureFormat::k_16: t.bytesPerBlockLog2 = 1; break;
            case xn::TextureFormat::k_16_16_16_16: case xn::TextureFormat::k_16_16_16_16_FLOAT: t.bytesPerBlockLog2 = 3; break;
            case xn::TextureFormat::k_DXT1: t.bytesPerBlockLog2 = 3; break;
            case xn::TextureFormat::k_DXT2_3: case xn::TextureFormat::k_DXT4_5: case xn::TextureFormat::k_DXN: t.bytesPerBlockLog2 = 4; break;
            default: t.bytesPerBlockLog2 = 2; break;
            }
            uint32_t pitchTexels = t.fetch.pitch << 5;
            t.pitchBlocks = std::max<uint32_t>(32, ((pitchTexels / t.blockWidth) + 31) & ~31u);
            t.base = t.fetch.base_address << 12;
            // Slices (3D) and faces (cube) follow each other, each padded to 32 block rows (3D: 32x32x4 tiles).
            uint32_t heightBlocks = (t.height + t.blockWidth - 1) / t.blockWidth;
            t.heightBlocksAligned = std::max<uint32_t>(32, (heightBlocks + 31) & ~31u);
            t.tiled = t.fetch.tiled;
            t.ok = t.base != 0;
            static std::mutex logLock;
            static std::unordered_map<uint64_t, bool> logged;
            uint64_t key = (uint64_t(t.base) << 20) ^ (uint64_t(format) << 8) ^ t.width;
            bool dumpNow = false;
            {
                std::lock_guard lock(logLock);
                if (t.ok && logged.size() < 400 && logged.emplace(key, true).second)
                    dumpNow = true, log("render: texture %u: format %u, %ux%u, pitch %u, %s, endian %u, base 0x%08X, dimension %u, mips %u-%u, swizzle 0x%03X",
                        fetchIndex, uint32_t(format), t.width, t.height, t.fetch.pitch << 5, t.tiled ? "tiled" : "linear",
                        uint32_t(t.fetch.endianness), t.base, uint32_t(t.fetch.dimension), t.fetch.mip_min_level,
                        t.fetch.mip_max_level, t.fetch.swizzle);
            }
            if (t.ok && dumpNow) dumpTexture(t, fetchIndex);
            return t;
        }

        Texel sampleTexel(const TextureInfo& t, int x, int y, int z = 0)
        {
            Texel texel{ { 1, 0, 1, 1 } };  // magenta for formats not handled yet
            int bx = x / int(t.blockWidth), by = y / int(t.blockWidth);
            int64_t offset;
            if (t.dimension == 2)
            {
                uint32_t depthAligned = (t.depth + 3) & ~3u;
                (void)depthAligned;
                offset = t.tiled ? xe::gpu::texture_address::Tiled3D(bx, by, z, t.pitchBlocks, t.heightBlocksAligned, t.bytesPerBlockLog2)
                                 : ((int64_t(z) * t.heightBlocksAligned + by) * t.pitchBlocks + bx) << t.bytesPerBlockLog2;
            }
            else
            {
                offset = t.tiled ? xe::gpu::texture_address::Tiled2D(bx, by, t.pitchBlocks, t.bytesPerBlockLog2)
                                 : (int64_t(by) * t.pitchBlocks + bx) << t.bytesPerBlockLog2;
                if (z) offset += (int64_t(z) * t.heightBlocksAligned * t.pitchBlocks) << t.bytesPerBlockLog2;  // cube face
            }
            const uint8_t* p = physical(t.base + uint32_t(offset));
            decodeTexel(t.fetch.format, p, uint32_t(t.fetch.endianness), x % int(t.blockWidth), y % int(t.blockWidth), texel);
            return texel;
        }

        // NFSC_DUMP_TEXTURES=1: the first time a texture is used, save its top mip level (as decoded here)
        // to nfsc-data/textures, named by address, format and size, to check decoding against the game.
        void dumpTexture(const TextureInfo& t, uint32_t fetchIndex)
        {
            static bool on = [] { const char* v = std::getenv("NFSC_DUMP_TEXTURES"); return v && v[0] == '1'; }();
            if (!on || t.width > 2048 || t.height > 2048) return;
            std::vector<uint32_t> rgba(size_t(t.width) * t.height);
            int sw = int(t.fetch.swizzle);
            for (uint32_t y = 0; y < t.height; y++)
                for (uint32_t x = 0; x < t.width; x++)
                {
                    Texel tx = sampleTexel(t, int(x), int(y));
                    float out[4];
                    for (int c = 0; c < 4; c++)
                    {
                        int sel = (sw >> (3 * c)) & 7;
                        out[c] = sel < 4 ? tx.c[sel] : (sel == 5 ? 1.0f : 0.0f);
                    }
                    uint32_t p = 0;
                    for (int c = 0; c < 3; c++) p |= uint32_t(std::lround(std::clamp(out[c], 0.0f, 1.0f) * 255.0f)) << (8 * c);
                    rgba[size_t(y) * t.width + x] = p;
                }
            auto dir = files::DataDir() / "textures";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            char name[96];
            std::snprintf(name, sizeof name, "tex_%08X_fmt%u_%ux%u_%s_e%u.bmp", t.base, uint32_t(t.fetch.format), t.width, t.height,
                          t.tiled ? "tiled" : "linear", uint32_t(t.fetch.endianness));
            writeBmp(dir / name, rgba.data(), t.width, t.height, t.width);
        }

        int wrapCoordinate(int i, int size, xn::ClampMode mode)
        {
            switch (mode)
            {
            case xn::ClampMode::kRepeat: i %= size; return i < 0 ? i + size : i;
            case xn::ClampMode::kMirroredRepeat:
            {
                int period = 2 * size;
                i %= period; if (i < 0) i += period;
                return i < size ? i : period - 1 - i;
            }
            default: return std::clamp(i, 0, size - 1);
            }
        }

        // ---- The environment the shaders run in ----
        struct Env : Environment
        {
            // The draw's texture fetch constants, decoded once per draw (shared by all pixel threads).
            TextureInfo textures[32];
            void LoadTextures() { for (uint32_t i = 0; i < 32; i++) textures[i] = textureInfo(i); }

            Float4 VertexFetch(const ParsedVertexFetchInstruction& op, uint32_t fetchConstant, float index) override
            {
                Float4 out{ { 0, 0, 0, 1.0f } };
                uint32_t r = XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + fetchConstant * 2;
                xn::xe_gpu_vertex_fetch_t vf;
                vf.dword_0 = reg(r);
                vf.dword_1 = reg(r + 1);
                const auto& a = op.attributes;
                int vertex = a.is_index_rounded ? int(std::floor(index + 0.5f)) : int(std::floor(index));
                uint32_t address = vf.address * 4 + uint32_t((int64_t(vertex) * a.stride + a.offset) * 4);
                const uint8_t* p = physical(address);
                uint32_t endian = uint32_t(vf.endian);
                auto dw = [&](int i) { return loadGpu(p + i * 4, endian); };
                auto f32 = [&](int i) { uint32_t v = dw(i); float f; std::memcpy(&f, &v, 4); return f; };
                auto half = [](uint32_t h) {
                    uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 31, mant = h & 1023;
                    float f = exp == 0 ? std::ldexp(float(mant), -24) : exp == 31 ? INFINITY : std::ldexp(float(mant | 1024), int(exp) - 25);
                    return sign ? -f : f;
                };
                auto norm = [&](uint32_t v, int bits) -> float {
                    if (a.is_integer)
                        return a.is_signed ? float(int32_t(v << (32 - bits)) >> (32 - bits)) : float(v);
                    if (a.is_signed)
                    {
                        int32_t s = int32_t(v << (32 - bits)) >> (32 - bits);
                        return std::max(float(s) / float((1 << (bits - 1)) - 1), -1.0f);
                    }
                    return float(v) / float((1ull << bits) - 1);
                };
                switch (a.data_format)
                {
                case xn::VertexFormat::k_32_FLOAT: out[0] = f32(0); break;
                case xn::VertexFormat::k_32_32_FLOAT: out[0] = f32(0); out[1] = f32(1); break;
                case xn::VertexFormat::k_32_32_32_FLOAT: out[0] = f32(0); out[1] = f32(1); out[2] = f32(2); break;
                case xn::VertexFormat::k_32_32_32_32_FLOAT: for (int i = 0; i < 4; i++) out[i] = f32(i); break;
                case xn::VertexFormat::k_32: out[0] = norm(dw(0), 32); break;
                case xn::VertexFormat::k_32_32: out[0] = norm(dw(0), 32); out[1] = norm(dw(1), 32); break;
                case xn::VertexFormat::k_32_32_32_32: for (int i = 0; i < 4; i++) out[i] = norm(dw(i), 32); break;
                case xn::VertexFormat::k_8_8_8_8: { uint32_t v = dw(0); for (int i = 0; i < 4; i++) out[i] = norm((v >> (8 * i)) & 0xFF, 8); break; }
                case xn::VertexFormat::k_2_10_10_10:
                { uint32_t v = dw(0); out[0] = norm(v & 0x3FF, 10); out[1] = norm((v >> 10) & 0x3FF, 10); out[2] = norm((v >> 20) & 0x3FF, 10); out[3] = norm(v >> 30, 2); break; }
                case xn::VertexFormat::k_16_16: { uint32_t v = dw(0); out[0] = norm(v & 0xFFFF, 16); out[1] = norm(v >> 16, 16); break; }
                case xn::VertexFormat::k_16_16_16_16:
                { uint32_t v = dw(0), w = dw(1); out[0] = norm(v & 0xFFFF, 16); out[1] = norm(v >> 16, 16); out[2] = norm(w & 0xFFFF, 16); out[3] = norm(w >> 16, 16); break; }
                case xn::VertexFormat::k_16_16_FLOAT: { uint32_t v = dw(0); out[0] = half(v & 0xFFFF); out[1] = half(v >> 16); break; }
                case xn::VertexFormat::k_16_16_16_16_FLOAT:
                { uint32_t v = dw(0), w = dw(1); out[0] = half(v & 0xFFFF); out[1] = half(v >> 16); out[2] = half(w & 0xFFFF); out[3] = half(w >> 16); break; }
                default: break;
                }
                if (a.exp_adjust)
                    for (int i = 0; i < 4; i++) out[i] = std::ldexp(out[i], a.exp_adjust);
                return out;
            }

            Float4 TextureFetch(const ParsedTextureFetchInstruction& op, uint32_t fetchConstant, const Float4& uv) override
            {
                Float4 out{ { 0, 0, 0, 0 } };
                const TextureInfo& t = textures[fetchConstant & 31];
                if (!t.ok)
                {
                    out[3] = 1;
                    if (tDebugPixel) log("pixel debug:   tfetch slot %u: no texture", fetchConstant & 31);
                    return out;
                }
                struct DebugOut { const Float4& o; uint32_t slot; const TextureInfo& t; float u, v;
                    ~DebugOut() { if (tDebugPixel) log("pixel debug:   tfetch slot %u fmt %u %ux%u base 0x%08X at (%.3f, %.3f) -> (%.3f %.3f %.3f %.3f)",
                        slot, uint32_t(t.fetch.format), t.width, t.height, t.base, u, v, o[0], o[1], o[2], o[3]); } }
                    dbg{ out, fetchConstant & 31, t, uv[0], uv[1] };
                float u = uv[0], v = uv[1];
                if (!op.attributes.unnormalized_coordinates) { u *= float(t.width); v *= float(t.height); }
                u += op.attributes.offset_x; v += op.attributes.offset_y;
                auto filter = op.attributes.mag_filter == xn::TextureFilter::kUseFetchConst ? t.fetch.mag_filter : op.attributes.mag_filter;
                // The third coordinate: a 3D texture's slice (blended between two), or a cube map's face.
                int z0 = 0, z1 = 0; float wz = 0;
                if (t.dimension == 2)
                {
                    float w = (op.attributes.unnormalized_coordinates ? uv[2] : uv[2] * float(t.depth)) - 0.5f;
                    z0 = int(std::floor(w)); wz = w - float(z0);
                    z1 = wrapCoordinate(z0 + 1, int(t.depth), t.fetch.clamp_z);
                    z0 = wrapCoordinate(z0, int(t.depth), t.fetch.clamp_z);
                    if (filter != xn::TextureFilter::kLinear) { if (wz >= 0.5f) z0 = z1; wz = 0; }
                }
                else if (t.dimension == 3)
                {
                    // After the shader's cube instruction, x and y are in [1, 2) on the face (Xenia's
                    // convention), and z is the face index.
                    z0 = z1 = std::clamp(int(uv[2]), 0, 5);
                    if (!op.attributes.unnormalized_coordinates)
                    {
                        u = (uv[0] - 1.0f) * float(t.width) + op.attributes.offset_x;
                        v = (uv[1] - 1.0f) * float(t.height) + op.attributes.offset_y;
                    }
                }
                auto sample2d = [&](int z) {
                    Texel r;
                    if (filter == xn::TextureFilter::kLinear)
                    {
                        float fu = u - 0.5f, fv = v - 0.5f;
                        int x0 = int(std::floor(fu)), y0 = int(std::floor(fv));
                        float wx = fu - float(x0), wy = fv - float(y0);
                        Texel s[4];
                        for (int j = 0; j < 4; j++)
                            s[j] = sampleTexel(t, wrapCoordinate(x0 + (j & 1), int(t.width), t.fetch.clamp_x),
                                               wrapCoordinate(y0 + (j >> 1), int(t.height), t.fetch.clamp_y), z);
                        for (int c = 0; c < 4; c++)
                            r.c[c] = (s[0].c[c] * (1 - wx) + s[1].c[c] * wx) * (1 - wy) + (s[2].c[c] * (1 - wx) + s[3].c[c] * wx) * wy;
                    }
                    else
                        r = sampleTexel(t, wrapCoordinate(int(std::floor(u)), int(t.width), t.fetch.clamp_x),
                                        wrapCoordinate(int(std::floor(v)), int(t.height), t.fetch.clamp_y), z);
                    return r;
                };
                Texel texel = sample2d(z0);
                if (wz > 0 && z1 != z0)
                {
                    Texel b = sample2d(z1);
                    for (int c = 0; c < 4; c++) texel.c[c] = texel.c[c] * (1 - wz) + b.c[c] * wz;
                }
                // The fetch constant's swizzle: 3 bits per component (0-3 = channel, 4 = 0, 5 = 1).
                for (int i = 0; i < 4; i++)
                {
                    uint32_t s = (t.fetch.swizzle >> (3 * i)) & 7;
                    out[i] = s < 4 ? texel.c[s] : (s == 5 ? 1.0f : 0.0f);
                }
                return out;
            }
        };

        // ---- A pool of threads for rasterizing: big triangles are split into bands of rows ----
        // (pixels of one triangle never overlap, so bands can be shaded in any order).
        class RowPool
        {
        public:
            RowPool()
            {
                unsigned n = std::thread::hardware_concurrency();
                workers_ = n > 4 ? int(n) - 3 : 1;  // leave cores for the game's own threads
                for (int i = 0; i < workers_; i++) std::thread([this] { loop(); }).detach();
            }
            int Workers() const { return workers_ + 1; }
            void Run(int bands, const std::function<void(int)>& job)
            {
                {
                    std::lock_guard lock(m_);
                    job_ = &job; bands_ = bands; next_ = 0; done_ = 0; generation_++;
                }
                cv_.notify_all();
                work();
                std::unique_lock lock(m_);
                doneCv_.wait(lock, [&] { return done_ == bands_; });
                job_ = nullptr;
            }
        private:
            void work()
            {
                for (;;)
                {
                    int band;
                    const std::function<void(int)>* job;
                    {
                        std::lock_guard lock(m_);
                        if (!job_ || next_ >= bands_) return;
                        band = next_++; job = job_;
                    }
                    (*job)(band);
                    std::lock_guard lock(m_);
                    if (++done_ == bands_) doneCv_.notify_all();
                }
            }
            void loop()
            {
                uint64_t seen = 0;
                for (;;)
                {
                    {
                        std::unique_lock lock(m_);
                        cv_.wait(lock, [&] { return generation_ != seen; });
                        seen = generation_;
                    }
                    work();
                }
            }
            int workers_;
            std::mutex m_;
            std::condition_variable cv_, doneCv_;
            const std::function<void(int)>* job_ = nullptr;
            int bands_ = 0, next_ = 0, done_ = 0;
            uint64_t generation_ = 0;
        };

        RowPool& rowPool() { static RowPool pool; return pool; }

        // While a whole draw is split into bands of rows (see Draw), each worker only fills the rows of
        // its band, and every band goes through all of the draw's triangles in order, so pixels are still
        // written in submission order.
        thread_local int tlBandY0 = 0, tlBandY1 = 1 << 30;
        thread_local bool tlInBand = false;

        template<class F> void parallelRows(int y0, int y1, int pixels, F&& rows)
        {
            RowPool& pool = rowPool();
            int height = y1 - y0;
            if (tlInBand || pixels < 8192 || height < 8) { rows(y0, y1); return; }
            int bands = std::min(height / 4, pool.Workers() * 4);
            std::function<void(int)> job = [&](int band) {
                int start = y0 + height * band / bands, end = y0 + height * (band + 1) / bands;
                rows(start, end);
            };
            pool.Run(bands, job);
        }

        // ---- Fixed-function state for a draw ----
        // A vertex in clip space (c*: divide by cw for normalized device coordinates), and on screen.
        struct Vertex { Float4 position; Float4 interpolators[16]; float cx, cy, cz, cw; float sx, sy, sz, invW; bool valid; };

        float blendFactor(xn::BlendFactor f, const float* src, const float* dst, const float* constant, int c)
        {
            switch (f)
            {
            case xn::BlendFactor::kZero: return 0;
            case xn::BlendFactor::kOne: return 1;
            case xn::BlendFactor::kSrcColor: return src[c];
            case xn::BlendFactor::kOneMinusSrcColor: return 1 - src[c];
            case xn::BlendFactor::kSrcAlpha: return src[3];
            case xn::BlendFactor::kOneMinusSrcAlpha: return 1 - src[3];
            case xn::BlendFactor::kDstColor: return dst[c];
            case xn::BlendFactor::kOneMinusDstColor: return 1 - dst[c];
            case xn::BlendFactor::kDstAlpha: return dst[3];
            case xn::BlendFactor::kOneMinusDstAlpha: return 1 - dst[3];
            case xn::BlendFactor::kConstantColor: return constant[c];
            case xn::BlendFactor::kOneMinusConstantColor: return 1 - constant[c];
            case xn::BlendFactor::kConstantAlpha: return constant[3];
            case xn::BlendFactor::kOneMinusConstantAlpha: return 1 - constant[3];
            case xn::BlendFactor::kSrcAlphaSaturate: return c == 3 ? 1.0f : std::min(src[3], 1 - dst[3]);
            default: return 1;
            }
        }

        float combine(xn::BlendOp op, float s, float d)
        {
            switch (op)
            {
            case xn::BlendOp::kSubtract: return s - d;
            case xn::BlendOp::kMin: return std::min(s, d);
            case xn::BlendOp::kMax: return std::max(s, d);
            case xn::BlendOp::kRevSubtract: return d - s;
            default: return s + d;
            }
        }

        bool compare(uint32_t func, float a, float b)
        {
            switch (func & 7)
            {
            case 0: return false;
            case 1: return a < b;
            case 2: return a == b;
            case 3: return a <= b;
            case 4: return a > b;
            case 5: return a != b;
            case 6: return a >= b;
            default: return true;
            }
        }

        uint32_t packColor(const float* c)
        {
            uint32_t out = 0;
            for (int i = 0; i < 4; i++)
                out |= uint32_t(std::lround(std::clamp(c[i], 0.0f, 1.0f) * 255.0f)) << (8 * i);
            return out;
        }
        void unpackColor(uint32_t v, float* c) { for (int i = 0; i < 4; i++) c[i] = float((v >> (8 * i)) & 0xFF) / 255.0f; }

        // ---- Resolve: EDRAM -> guest memory (tiled 32 bpp), plus clears ----
        void resolve()
        {
            auto copyControl = regAs<reg::RB_COPY_CONTROL>(XE_GPU_REG_RB_COPY_CONTROL);
            auto surface = regAs<reg::RB_SURFACE_INFO>(XE_GPU_REG_RB_SURFACE_INFO);
            uint32_t pitch = std::max<uint32_t>(surface.surface_pitch, 1);
            uint32_t msaaSamples = uint32_t(surface.msaa_samples);
            bool depth = copyControl.copy_src_select >= 4;
            bool srcWide = false;
            uint32_t base;
            if (depth) { auto di = regAs<reg::RB_DEPTH_INFO>(XE_GPU_REG_RB_DEPTH_INFO); base = (di.depth_base & 0xFFF); }
            else
            {
                static const uint32_t infos[4] = { XE_GPU_REG_RB_COLOR_INFO, XE_GPU_REG_RB_COLOR1_INFO, XE_GPU_REG_RB_COLOR2_INFO, XE_GPU_REG_RB_COLOR3_INFO };
                auto ci = regAs<reg::RB_COLOR_INFO>(infos[copyControl.copy_src_select & 3]);
                base = (ci.color_base & 0xFFF);
                srcWide = isWideFormat(uint32_t(ci.color_format));
            }

            // The rectangle: the copy draw's three vertices, in vertex fetch constant 0 (float2 each).
            xn::xe_gpu_vertex_fetch_t vf;
            vf.dword_0 = reg(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0);
            vf.dword_1 = reg(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 1);
            const uint8_t* vp = physical(vf.address * 4);
            float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
            for (int i = 0; i < 3; i++)
            {
                uint32_t xv = loadGpu(vp + i * 8, uint32_t(vf.endian)), yv = loadGpu(vp + i * 8 + 4, uint32_t(vf.endian));
                float x, y; std::memcpy(&x, &xv, 4); std::memcpy(&y, &yv, 4);
                minX = std::min(minX, x); maxX = std::max(maxX, x); minY = std::min(minY, y); maxY = std::max(maxY, y);
            }
            auto windowOffset = regAs<reg::PA_SC_WINDOW_OFFSET>(XE_GPU_REG_PA_SC_WINDOW_OFFSET);
            int x0 = std::max(0, int(minX) + windowOffset.window_x_offset), y0 = std::max(0, int(minY) + windowOffset.window_y_offset);
            int x1 = std::min(int(pitch), int(maxX) + windowOffset.window_x_offset), y1 = std::min(4096, int(maxY) + windowOffset.window_y_offset);
            {
                // Like the hardware (and Xenia), a resolve only covers the scissor rectangle. With
                // predicated tiling Direct3D asks for the whole screen and the scissor limits it to the
                // current tile; without this, rows past the tile wrap around EDRAM and get cleared.
                uint32_t tl = reg(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL), br = reg(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
                uint32_t stl = reg(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL), sbr = reg(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR);
                int wox = (tl >> 31) ? 0 : windowOffset.window_x_offset, woy = (tl >> 31) ? 0 : windowOffset.window_y_offset;
                x0 = std::max({ x0, int(tl & 0x7FFF) + wox, int(stl & 0x7FFF) });
                y0 = std::max({ y0, int((tl >> 16) & 0x7FFF) + woy, int((stl >> 16) & 0x7FFF) });
                x1 = std::min({ x1, int(br & 0x7FFF) + wox, int(sbr & 0x7FFF) });
                y1 = std::min({ y1, int((br >> 16) & 0x7FFF) + woy, int((sbr >> 16) & 0x7FFF) });
            }
            if (x1 <= x0 || y1 <= y0) return;

            auto destInfo = regAs<reg::RB_COPY_DEST_INFO>(XE_GPU_REG_RB_COPY_DEST_INFO);
            auto destPitch = regAs<reg::RB_COPY_DEST_PITCH>(XE_GPU_REG_RB_COPY_DEST_PITCH);
            uint32_t destBase = reg(XE_GPU_REG_RB_COPY_DEST_BASE);
            uint32_t dPitch = std::max<uint32_t>(destPitch.copy_dest_pitch, 1), dHeight = std::max<uint32_t>(destPitch.copy_dest_height, 1);
            uint32_t pitchAligned = (dPitch + 31) & ~31u;

            if (copyControl.copy_command != xn::CopyCommand::kNull && copyControl.copy_command != xn::CopyCommand::kConvertTo1111 &&
                copyControl.copy_command != xn::CopyCommand::kNull && destBase)
            {
                // With predicated tiling, Direct3D resolves each tile with the destination base moved down
                // to that tile's first row (whole 32-row tile groups, so the offset is linear in rows).
                // Put such a resolve into the picture of the surface it belongs to.
                uint32_t key = destBase & 0x1FFFFFFF;
                int rowOffset = 0;
                auto fmt0 = xn::TextureFormat(uint32_t(destInfo.copy_dest_format));
                uint32_t bppBytes = (fmt0 == xn::TextureFormat::k_16_16_16_16 || fmt0 == xn::TextureFormat::k_16_16_16_16_FLOAT) ? 8
                                    : (fmt0 == xn::TextureFormat::k_5_6_5 ? 2 : 4);
                if (!gResolved.count(key))
                {
                    auto above = gResolved.upper_bound(key);
                    if (above != gResolved.begin())
                    {
                        --above;
                        uint32_t delta = key - above->first, rowBytes = pitchAligned * bppBytes;
                        if (above->second.width == dPitch && rowBytes && delta % rowBytes == 0 &&
                            delta / rowBytes < above->second.height)
                        {
                            rowOffset = int(delta / rowBytes);
                            key = above->first;
                        }
                    }
                }
                {
                    static int logged = 0;
                    if (logged++ < 60)
                        log("render: resolve %d,%d..%d,%d (window offset %d,%d) to 0x%08X pitch %u height %u format %u%s",
                            x0, y0, x1, y1, int(windowOffset.window_x_offset), int(windowOffset.window_y_offset), destBase, dPitch,
                            dHeight, uint32_t(fmt0), rowOffset ? " (a lower tile of an earlier surface)" : "");
                }
                Image& image = gResolved[key];
                // Keep what earlier resolves wrote: each tile fills only its own rows.
                if (rowOffset == 0 && (image.width != dPitch || image.height != dHeight || image.rgba.size() != size_t(dPitch) * dHeight))
                {
                    image.width = dPitch; image.height = dHeight;
                    image.rgba.assign(size_t(dPitch) * dHeight, 0xFF000000);
                }
                uint32_t endian = uint32_t(destInfo.copy_dest_endian) & 3;
                bool swapRB = destInfo.copy_dest_swap;
                auto destFormat = xn::TextureFormat(uint32_t(destInfo.copy_dest_format));
                float scale = std::ldexp(1.0f, int(destInfo.copy_dest_exp_bias));
                bool wide = destFormat == xn::TextureFormat::k_16_16_16_16 || destFormat == xn::TextureFormat::k_16_16_16_16_FLOAT;
                {
                    static std::mutex fl; static std::unordered_map<uint32_t, bool> seen;
                    std::lock_guard g(fl);
                    if (seen.size() < 32 && seen.emplace(uint32_t(destFormat) | (uint32_t(destInfo.copy_dest_exp_bias & 63) << 8), true).second)
                        log("render: resolve to texture format %u (exponent bias %d, swap %u)", uint32_t(destFormat),
                            int(destInfo.copy_dest_exp_bias), uint32_t(swapRB));
                }
                auto u = [](float v, int bits) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * float((1u << bits) - 1))); };
                for (int y = y0; y < y1; y++)
                    for (int x = x0; x < x1; x++)
                    {
                        float c[4];
                        uint32_t rawDepth = 0;
                        if (depth)
                        {
                            // Depth is kept as D24S8 words, not in the colour shadow.
                            rawDepth = *edramPixel(base, pitch, x, y, false, msaaSamples);
                            float z = float(rawDepth >> 8) / 16777215.0f;
                            c[0] = c[1] = c[2] = z; c[3] = 1.0f;
                        }
                        else
                        {
                            const float* src = colorOf(edramPixel(base, pitch, x, y, srcWide, msaaSamples));
                            c[0] = src[0] * scale; c[1] = src[1] * scale; c[2] = src[2] * scale; c[3] = src[3];
                        }
                        int dx = x, dy = y;  // the destination keeps the rectangle's position
                        if (dx < 0 || dy < 0 || uint32_t(dx) >= dPitch || uint32_t(dy) >= dHeight) continue;
                        // The picture for the screen keeps the colours as rendered: the red/blue swap only
                        // changes the byte order in memory (the display controller reads it back that way).
                        if (uint32_t(dy + rowOffset) < image.height && uint32_t(dx) < image.width)
                            image.rgba[size_t(dy + rowOffset) * image.width + dx] = packColor(c);
                        if (swapRB) std::swap(c[0], c[2]);
                        uint32_t words[2] = { 0, 0 };
                        switch (destFormat)
                        {
                        case xn::TextureFormat::k_2_10_10_10:
                            words[0] = u(c[0], 10) | (u(c[1], 10) << 10) | (u(c[2], 10) << 20) | (u(c[3], 2) << 30); break;
                        case xn::TextureFormat::k_16_16_16_16_FLOAT:
                            words[0] = toHalf(c[0]) | (uint32_t(toHalf(c[1])) << 16);
                            words[1] = toHalf(c[2]) | (uint32_t(toHalf(c[3])) << 16); break;
                        case xn::TextureFormat::k_16_16_FLOAT:
                            words[0] = toHalf(c[0]) | (uint32_t(toHalf(c[1])) << 16); break;
                        case xn::TextureFormat::k_16_16_16_16:
                            words[0] = u(c[0], 16) | (u(c[1], 16) << 16); words[1] = u(c[2], 16) | (u(c[3], 16) << 16); break;
                        case xn::TextureFormat::k_16_16:
                            words[0] = u(c[0], 16) | (u(c[1], 16) << 16); break;
                        case xn::TextureFormat::k_32_FLOAT:
                            std::memcpy(&words[0], &c[0], 4); break;
                        case xn::TextureFormat::k_5_6_5:
                            words[0] = u(c[0], 5) | (u(c[1], 6) << 5) | (u(c[2], 5) << 11); break;
                        default:
                            words[0] = packColor(c); break;
                        }
                        if (depth) { words[0] = rawDepth; words[1] = 0; }  // depth resolves copy the D24S8 words as they are
                        if (destFormat == xn::TextureFormat::k_5_6_5)
                        {
                            int64_t off = xe::gpu::texture_address::Tiled2D(dx, dy, pitchAligned, 1);
                            uint16_t h = uint16_t(words[0]);
                            if (endian == 1 || endian == 2) h = __builtin_bswap16(h);
                            std::memcpy(physical(destBase + uint32_t(off)), &h, 2);
                            continue;
                        }
                        int64_t off = xe::gpu::texture_address::Tiled2D(dx, dy, pitchAligned, wide ? 3 : 2);
                        for (int w = 0; w < (wide ? 2 : 1); w++)
                        {
                            uint32_t storedWord = swapEndian(words[w], endian);
                            std::memcpy(physical(destBase + uint32_t(off) + w * 4), &storedWord, 4);
                        }
                    }
                gResolves++;
                if (gCaptureState == 1)
                {
                    uint64_t draws = gDrawsDone.load();
                    log("capture %02d: %s resolve from edram %u (pitch %u, msaa %u) rect %d,%d..%d,%d window %d,%d -> 0x%08X %ux%u format %u%s; %llu draws before it",
                        gCaptureIndex, depth ? "depth" : "color", base, pitch, uint32_t(surface.msaa_samples), x0, y0, x1, y1,
                        int(windowOffset.window_x_offset), int(windowOffset.window_y_offset), destBase, dPitch, dHeight,
                        uint32_t(destFormat), rowOffset ? " (lower tile)" : "", (unsigned long long)(draws - gCaptureLastDraws));
                    gCaptureLastDraws = draws;
                    auto dir = files::FramesDir();
                    if (dir.empty()) dir = files::DataDir() / "frames";  // only with NFSC_CAPTURE (a debug switch)
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    char name[64];
                    std::snprintf(name, sizeof name, "cap_%02d_%08X.bmp", gCaptureIndex++, key);
                    writeBmp(dir / name, image.rgba.data(), image.width, image.height, image.width);
                }
            }

            if (copyControl.color_clear_enable && !depth)
            {
                uint32_t clear = reg(XE_GPU_REG_RB_COLOR_CLEAR);
                // RB_COLOR_CLEAR is ARGB; the EDRAM model keeps R in the low byte.
                uint32_t v = (clear & 0xFF00FF00) | ((clear & 0xFF) << 16) | ((clear >> 16) & 0xFF);
                float c[4]; unpackColor(v, c);
                for (int y = y0; y < y1; y++)
                    for (int x = x0; x < x1; x++)
                    {
                        uint32_t* sample = edramPixel(base, pitch, x, y, srcWide, msaaSamples);
                        *sample = v;
                        std::memcpy(colorOf(sample), c, sizeof c);
                    }
            }
            if (copyControl.depth_clear_enable)
            {
                auto di = regAs<reg::RB_DEPTH_INFO>(XE_GPU_REG_RB_DEPTH_INFO);
                uint32_t dbase = (di.depth_base & 0xFFF);
                uint32_t clear = reg(XE_GPU_REG_RB_DEPTH_CLEAR);
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) *edramPixel(dbase, pitch, x, y, false, msaaSamples) = clear;
            }
        }

        // NFSC_WATCH_PIXELS=x,y;x,y...: EDRAM pixels whose writes are logged during a frame capture.
        bool isWatched(int x, int y)
        {
            static std::vector<std::pair<int, int>> watch = [] {
                std::vector<std::pair<int, int>> w;
                if (const char* v = std::getenv("NFSC_WATCH_PIXELS"))
                    for (const char* q = v; *q;)
                    {
                        int px, py, n = 0;
                        if (std::sscanf(q, "%d,%d%n", &px, &py, &n) != 2) break;
                        w.emplace_back(px, py); q += n; if (*q == ';') q++;
                    }
                return w;
            }();
            for (auto& [wx, wy] : watch) if (wx == x && wy == y) return true;
            return false;
        }

        // ---- Drawing ----
        struct DrawState
        {
            uint32_t pitch, colorBase, depthBase, colorFormat, msaa = 0;
            int nearClip = 1;  // 0 none, 1 Direct3D (z >= 0), 2 OpenGL (z >= -w)
            uint64_t vsHash;
            bool depthTest, depthWrite; uint32_t depthFunc;
            reg::RB_BLENDCONTROL blend; bool blendOn;
            uint32_t colorMask;
            bool alphaTest; uint32_t alphaFunc; float alphaRef;
            float blendConstant[4];
            int scissorX0, scissorY0, scissorX1, scissorY1;
            float pixelCenter;
            bool perspective;
            uint32_t interpolatorCount;
            bool cullFront, cullBack, frontCcw;
            float xs, xo, ys, yo, zs, zo, addX, addY;  // viewport and window offset
        };

        void project(const DrawState& d, Vertex& v)
        {
            v.invW = v.cw != 0.0f ? 1.0f / v.cw : 0.0f;
            v.sx = v.cx * v.invW * d.xs + d.xo + d.addX;
            v.sy = v.cy * v.invW * d.ys + d.yo + d.addY;
            v.sz = v.cz * v.invW * d.zs + d.zo;
        }

        Vertex lerpVertex(const Vertex& a, const Vertex& b, float t)
        {
            Vertex v = a;
            v.cx = a.cx + (b.cx - a.cx) * t; v.cy = a.cy + (b.cy - a.cy) * t;
            v.cz = a.cz + (b.cz - a.cz) * t; v.cw = a.cw + (b.cw - a.cw) * t;
            for (int k = 0; k < 16; k++)
                for (int n = 0; n < 4; n++)
                    v.interpolators[k][n] = a.interpolators[k][n] + (b.interpolators[k][n] - a.interpolators[k][n]) * t;
            return v;
        }

        bool shadePixel(const DrawState& d, Env& env, const Program& ps, int x, int y, const Vertex* v[3], const float* bary, float z)
        {
            // Depth test against the D24S8 depth buffer.
            uint32_t* depthPixel = d.depthTest || d.depthWrite ? edramPixel(d.depthBase, d.pitch, x, y, false, d.msaa) : nullptr;
            if (d.depthTest)
            {
                float stored = float(*depthPixel >> 8) / 16777215.0f;
                if (!compare(d.depthFunc, z, stored))
                {
                    if (gCaptureState == 1 && isWatched(x, y))
                        log("watch %d,%d: draw %llu ps %016llX failed the depth test (func %u, z %.4f, stored %.4f)", x, y,
                            (unsigned long long)gDrawsDone.load(), (unsigned long long)ps.hash, d.depthFunc, z, stored);
                    return false;
                }
            }
            ShaderState s;
            s.ClearRegisters(ps.registerCount);
            for (uint32_t i = 0; i < d.interpolatorCount && i < 16; i++)
                for (int c = 0; c < 4; c++)
                    s.r[i][c] = bary[0] * v[0]->interpolators[i][c] + bary[1] * v[1]->interpolators[i][c] + bary[2] * v[2]->interpolators[i][c];
            if (pixelDebugOn() && x >= 160 && x < 1120 && y >= 160 && y < 560)  // a pixel well inside the screen
            {
                static std::mutex dl; static std::unordered_map<uint64_t, bool> seen;
                std::lock_guard g(dl);
                uint64_t key = ps.hash ^ (d.vsHash * 31);
                if (seen.size() < 60 && seen.emplace(key, true).second)
                {
                    tDebugPixel = true;
                    log("pixel debug: ps %016llX vs %016llX at %d,%d (rt format %u, blend %u)", (unsigned long long)ps.hash,
                        (unsigned long long)d.vsHash, x, y, d.colorFormat, uint32_t(d.blendOn));
                    for (uint32_t i = 0; i < d.interpolatorCount && i < 8; i++)
                        log("pixel debug:   in r%u = (%.3f %.3f %.3f %.3f)", i, s.r[i][0], s.r[i][1], s.r[i][2], s.r[i][3]);
                }
            }
            Run(ps, env, s);
            if (tDebugPixel)
            {
                tDebugPixel = false;
                log("pixel debug:   out = (%.3f %.3f %.3f %.3f)%s", s.colors[0][0], s.colors[0][1], s.colors[0][2], s.colors[0][3],
                    s.killed ? " killed" : "");
            }
            if (s.killed) return false;
            float color[4] = { s.colors[0][0], s.colors[0][1], s.colors[0][2], s.colors[0][3] };
            if (d.alphaTest && !compare(d.alphaFunc, color[3], d.alphaRef)) return false;
            if (s.depthWritten) z = s.depth;
            uint32_t* pixel = edramPixel(d.colorBase, d.pitch, x, y, isWideFormat(d.colorFormat), d.msaa);
            float* stored = colorOf(pixel);
            float dst[4] = { stored[0], stored[1], stored[2], stored[3] };
            float out[4];
            if (d.blendOn)
            {
                for (int c = 0; c < 4; c++)
                {
                    bool alpha = c == 3;
                    auto sf = alpha ? d.blend.alpha_srcblend : d.blend.color_srcblend;
                    auto df = alpha ? d.blend.alpha_destblend : d.blend.color_destblend;
                    auto op = alpha ? d.blend.alpha_comb_fcn : d.blend.color_comb_fcn;
                    out[c] = combine(op, color[c] * blendFactor(sf, color, dst, d.blendConstant, c),
                                     dst[c] * blendFactor(df, color, dst, d.blendConstant, c));
                }
            }
            else std::memcpy(out, color, sizeof out);
            for (int c = 0; c < 4; c++) if (!(d.colorMask & (1u << c))) out[c] = dst[c];
            if (d.colorMask & 0xF)
            {
                clampToFormat(d.colorFormat, out);
                std::memcpy(stored, out, sizeof out);
                *pixel = packColor(out);
            }
            if (d.depthWrite)
                *depthPixel = (uint32_t(std::lround(std::clamp(z, 0.0f, 1.0f) * 16777215.0f)) << 8) | (*depthPixel & 0xFF);
            // NFSC_WATCH_PIXELS=x,y;x,y...: during a frame capture, log every write to those EDRAM pixels.
            if (gCaptureState == 1)
            {
                if (isWatched(x, y))
                        log("watch %d,%d: draw %llu ps %016llX vs %016llX base %u pitch %u fmt %u z %.4f src (%.3f %.3f %.3f %.3f) -> (%.3f %.3f %.3f %.3f)%s mask %X",
                            x, y, (unsigned long long)gDrawsDone.load(), (unsigned long long)ps.hash, (unsigned long long)d.vsHash,
                            d.colorBase, d.pitch, d.colorFormat, z, color[0], color[1], color[2], color[3], out[0], out[1], out[2], out[3],
                            d.blendOn ? " blend" : "", d.colorMask);
            }
            return true;
        }

        void rasterizeProjected(const DrawState& d, Env& env, const Program& ps, const Vertex& a, const Vertex& b, const Vertex& c)
        {
            float area = (b.sx - a.sx) * (c.sy - a.sy) - (b.sy - a.sy) * (c.sx - a.sx);
            if (area == 0 || !std::isfinite(area)) return;
            // Screen y points down, so a clockwise triangle on screen has positive area here.
            bool ccw = area < 0;
            bool front = d.frontCcw ? ccw : !ccw;
            if ((front && d.cullFront) || (!front && d.cullBack)) return;

            int x0 = std::max(d.scissorX0, int(std::floor(std::min({ a.sx, b.sx, c.sx }))));
            int x1 = std::min(d.scissorX1, int(std::ceil(std::max({ a.sx, b.sx, c.sx }))) + 1);
            int y0 = std::max(d.scissorY0, int(std::floor(std::min({ a.sy, b.sy, c.sy }))));
            int y1 = std::min(d.scissorY1, int(std::ceil(std::max({ a.sy, b.sy, c.sy }))) + 1);
            y0 = std::max(y0, tlBandY0); y1 = std::min(y1, tlBandY1);
            const Vertex* v[3] = { &a, &b, &c };
            if (x1 <= x0 || y1 <= y0) return;
            parallelRows(y0, y1, (x1 - x0) * (y1 - y0), [&](int yStart, int yEnd) {
            uint64_t shaded = 0;
            for (int y = yStart; y < yEnd; y++)
                for (int x = x0; x < x1; x++)
                {
                    float px = float(x) + d.pixelCenter, py = float(y) + d.pixelCenter;
                    float w0 = ((b.sx - px) * (c.sy - py) - (b.sy - py) * (c.sx - px)) / area;
                    float w1 = ((c.sx - px) * (a.sy - py) - (c.sy - py) * (a.sx - px)) / area;
                    float w2 = 1.0f - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    float z = w0 * a.sz + w1 * b.sz + w2 * c.sz;
                    float bary[3] = { w0, w1, w2 };
                    if (d.perspective)
                    {
                        float q0 = w0 * a.invW, q1 = w1 * b.invW, q2 = w2 * c.invW, sum = q0 + q1 + q2;
                        if (sum != 0) { bary[0] = q0 / sum; bary[1] = q1 / sum; bary[2] = q2 / sum; }
                    }
                    shaded += shadePixel(d, env, ps, x, y, v, bary, z);
                }
            gPixels += shaded;
            });
        }

        // indexAddress is a guest address (the command processor has translated it already).
        // Clips a triangle against the near plane (z >= 0 in Direct3D clip space, z >= -w in OpenGL's, and
        // always w > epsilon), then projects and rasterizes the pieces. Without the z plane, triangles that
        // reach behind the camera (a sky dome, the road) project to huge coordinates and get garbage depth.
        void rasterize(const DrawState& d, Env& env, const Program& ps, const Vertex& a, const Vertex& b, const Vertex& c)
        {
            if (!a.valid || !b.valid || !c.valid) return;
            constexpr float kNear = 1e-5f;
            auto zPlane = [&](const Vertex& v) { return d.nearClip == 1 ? v.cz : d.nearClip == 2 ? v.cz + v.cw : 1.0f; };
            auto inside = [&](const Vertex& v) { return v.cw > kNear && zPlane(v) >= 0.0f; };
            if (inside(a) && inside(b) && inside(c))
            {
                rasterizeProjected(d, env, ps, a, b, c);
                return;
            }
            Vertex poly[6] = { a, b, c };
            int n = 3;
            for (int plane = 0; plane < 2; plane++)
            {
                auto dist = [&](const Vertex& v) { return plane == 0 ? v.cw - kNear : zPlane(v); };
                Vertex out[6];
                int m = 0;
                for (int i = 0; i < n; i++)
                {
                    const Vertex& p = poly[i];
                    const Vertex& q = poly[(i + 1) % n];
                    float dp = dist(p), dq = dist(q);
                    if (dp >= 0) { if (m < 6) out[m++] = p; }
                    if ((dp >= 0) != (dq >= 0) && m < 6) out[m++] = lerpVertex(p, q, dp / (dp - dq));
                }
                n = m;
                for (int i = 0; i < n; i++) poly[i] = out[i];
                if (n < 3) return;
            }
            for (int i = 0; i < n; i++) project(d, poly[i]);
            for (int i = 1; i + 1 < n; i++) rasterizeProjected(d, env, ps, poly[0], poly[i], poly[i + 1]);
        }

        // indexAddress is a guest address (the command processor has translated it already).
        uint32_t readIndex(uint32_t indexAddress, uint32_t endian, bool is32, uint32_t i)
        {
            if (is32) return loadGpu(guest::base() + indexAddress + i * 4, endian);
            uint32_t d = loadGpu(guest::base() + indexAddress + (i & ~1u) * 2, endian);
            return (i & 1) ? (d >> 16) : (d & 0xFFFF);
        }
    }

    bool Capturing()
    {
        // Ends on its own after 30 s, in case no finished frame is presented.
        static std::chrono::steady_clock::time_point began;
        static bool seen = false;
        if (gCaptureState != 1) return false;
        if (!seen) { seen = true; began = std::chrono::steady_clock::now(); }
        if (std::chrono::steady_clock::now() - began > std::chrono::seconds(30)) { gCaptureState = 2; return false; }
        return true;
    }

    bool Enabled()
    {
        static bool on = !std::getenv("NFSC_RENDER") || std::getenv("NFSC_RENDER")[0] != '0';
        return on;
    }

    namespace
    {
        // Frame skipping: after a drawn frame, skip whole frames for NFSC_RENDER_INTERVAL_MS (default 250)
        // or three times as long as that frame took to draw, whichever is longer, so the game gets at
        // least three quarters of the time at full speed.
        std::atomic<bool> gDrawingThisFrame{true};
        std::chrono::steady_clock::time_point gFrameStart = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point gNextDraw = gFrameStart;
        std::atomic<uint64_t> gFramesDrawn{0}, gFramesSkipped{0};

        int intervalMs()
        {
            static int ms = [] { const char* v = std::getenv("NFSC_RENDER_INTERVAL_MS"); return v ? std::atoi(v) : 250; }();
            return ms;
        }

        double gLastFrameMs = 0;
        void nextFrame(bool drewThisFrame)
        {
            auto now = std::chrono::steady_clock::now();
            if (drewThisFrame)
                gLastFrameMs = double(std::chrono::duration_cast<std::chrono::microseconds>(now - gFrameStart).count()) / 1000.0;
            if (drewThisFrame)
                gNextDraw = now + std::max<std::chrono::steady_clock::duration>(std::chrono::milliseconds(intervalMs()),
                                                                                  3 * (now - gFrameStart));
            bool draw = now >= gNextDraw;
            if (draw) gFrameStart = now;
            gDrawingThisFrame = draw;
            (draw ? gFramesDrawn : gFramesSkipped)++;
        }
    }

    void LoadShader(uint32_t type, uint32_t address, uint32_t dwords)
    {
        if (!Enabled() || !dwords) return;
        const uint8_t* code = guest::base() + address;
        uint64_t hash = 0xCBF29CE484222325ull;
        for (uint32_t i = 0; i < dwords * 4; i++) hash = (hash ^ code[i]) * 0x100000001B3ull;
        hash ^= type;
        std::lock_guard lock(gLock);
        auto& program = gPrograms[hash];
        if (!program)
            program = Program::Build(type == 1 ? xn::ShaderType::kPixel : xn::ShaderType::kVertex,
                                     reinterpret_cast<const uint32_t*>(code), dwords, hash);
        (type == 1 ? gPixelShader : gVertexShader) = program;
    }

    void Draw(uint32_t initiatorValue, uint32_t indexAddress, uint32_t indexInfo, bool immediate)
    {
        if (!Enabled() || !gDrawingThisFrame) return;
        reg::VGT_DRAW_INITIATOR initiator;
        initiator.value = initiatorValue;
        auto mode = regAs<reg::RB_MODECONTROL>(XE_GPU_REG_RB_MODECONTROL);
        if (mode.edram_mode == xn::EdramMode::kCopy) { resolve(); return; }
        if (mode.edram_mode != xn::EdramMode::kColorDepth && mode.edram_mode != xn::EdramMode::kDepthOnly) return;

        std::shared_ptr<Program> vs, ps;
        {
            std::lock_guard lock(gLock);
            vs = gVertexShader; ps = gPixelShader;
        }
        if (!vs || !ps) return;
        uint32_t count = initiator.num_indices;
        if (!count) return;

        // Shader constants: each stage's 256 float4s start at its SQ_*_CONST base.
        static float vsConstants[1024], psConstants[1024];
        uint32_t vsBase = reg(XE_GPU_REG_SQ_VS_CONST) & 0x1FF, psBase = reg(XE_GPU_REG_SQ_PS_CONST) & 0x1FF;
        for (int i = 0; i < 1024; i++)
        {
            uint32_t v = reg(XE_GPU_REG_SHADER_CONSTANT_000_X + ((vsBase * 4 + i) & 2047));
            std::memcpy(&vsConstants[i], &v, 4);
            uint32_t p = reg(XE_GPU_REG_SHADER_CONSTANT_000_X + ((psBase * 4 + i) & 2047));
            std::memcpy(&psConstants[i], &p, 4);
        }
        static uint32_t bools[8], loops[32];
        for (int i = 0; i < 8; i++) bools[i] = reg(XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 + i);
        for (int i = 0; i < 32; i++) loops[i] = reg(XE_GPU_REG_SHADER_CONSTANT_LOOP_00 + i);

        static Env vsEnv, psEnv;
        psEnv.LoadTextures();
        vsEnv.LoadTextures();
        vsEnv.constants = vsConstants; vsEnv.boolConstants = bools; vsEnv.loopConstants = loops;
        psEnv.constants = psConstants; psEnv.boolConstants = bools; psEnv.loopConstants = loops;

        // Fixed-function state.
        DrawState d{};
        auto surface = regAs<reg::RB_SURFACE_INFO>(XE_GPU_REG_RB_SURFACE_INFO);
        d.pitch = std::max<uint32_t>(surface.surface_pitch, 1);
        d.msaa = uint32_t(surface.msaa_samples);
        {
            auto clip = regAs<reg::PA_CL_CLIP_CNTL>(XE_GPU_REG_PA_CL_CLIP_CNTL);
            d.nearClip = clip.clip_disable ? 0 : clip.dx_clip_space_def ? 1 : 2;
        }
        auto ci = regAs<reg::RB_COLOR_INFO>(XE_GPU_REG_RB_COLOR_INFO);
        d.colorBase = (ci.color_base & 0xFFF);
        d.colorFormat = uint32_t(ci.color_format);
        d.vsHash = vs ? vs->hash : 0;
        {
            static std::mutex fl; static bool seen[16] = {};
            std::lock_guard g(fl);
            if (!seen[d.colorFormat & 15]) { seen[d.colorFormat & 15] = true; log("render: first draw into a render target of format %u", d.colorFormat); }
        }
        auto di = regAs<reg::RB_DEPTH_INFO>(XE_GPU_REG_RB_DEPTH_INFO);
        d.depthBase = (di.depth_base & 0xFFF);
        {
            static std::mutex sl; static std::unordered_map<uint64_t, bool> seenSurfaces;
            std::lock_guard g(sl);
            uint64_t k = uint64_t(d.pitch) | (uint64_t(surface.msaa_samples) << 14) | (uint64_t(d.colorBase) << 16) |
                         (uint64_t(d.colorFormat) << 28) | (uint64_t(d.depthBase) << 32) | (uint64_t(mode.edram_mode) << 44);
            if (seenSurfaces.size() < 60 && seenSurfaces.emplace(k, true).second)
                log("render: surface: pitch %u, msaa %u, color base %u format %u, depth base %u format %u, edram mode %u",
                    d.pitch, uint32_t(surface.msaa_samples), d.colorBase, d.colorFormat, d.depthBase, uint32_t(di.depth_format),
                    uint32_t(mode.edram_mode));
        }
        auto dc = regAs<reg::RB_DEPTHCONTROL>(XE_GPU_REG_RB_DEPTHCONTROL);
        d.depthTest = dc.z_enable; d.depthWrite = dc.z_enable && dc.z_write_enable; d.depthFunc = uint32_t(dc.zfunc);
        d.blend = regAs<reg::RB_BLENDCONTROL>(XE_GPU_REG_RB_BLENDCONTROL0);
        d.blendOn = !(d.blend.color_srcblend == xn::BlendFactor::kOne && d.blend.color_destblend == xn::BlendFactor::kZero &&
                      d.blend.color_comb_fcn == xn::BlendOp::kAdd && d.blend.alpha_srcblend == xn::BlendFactor::kOne &&
                      d.blend.alpha_destblend == xn::BlendFactor::kZero && d.blend.alpha_comb_fcn == xn::BlendOp::kAdd);
        d.colorMask = mode.edram_mode == xn::EdramMode::kDepthOnly ? 0 : (reg(XE_GPU_REG_RB_COLOR_MASK) & 0xF);
        auto cc = regAs<reg::RB_COLORCONTROL>(XE_GPU_REG_RB_COLORCONTROL);
        d.alphaTest = cc.alpha_test_enable; d.alphaFunc = uint32_t(cc.alpha_func); d.alphaRef = regf(XE_GPU_REG_RB_ALPHA_REF);
        for (int i = 0; i < 4; i++) d.blendConstant[i] = regf(XE_GPU_REG_RB_BLEND_RED + i);
        uint32_t tl = reg(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL), br = reg(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
        uint32_t stl = reg(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL), sbr = reg(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR);
        auto windowOffset = regAs<reg::PA_SC_WINDOW_OFFSET>(XE_GPU_REG_PA_SC_WINDOW_OFFSET);
        int wox = (tl >> 31) ? 0 : windowOffset.window_x_offset, woy = (tl >> 31) ? 0 : windowOffset.window_y_offset;
        d.scissorX0 = std::max({ 0, int(tl & 0x7FFF) + wox, int(stl & 0x7FFF) });
        d.scissorY0 = std::max({ 0, int((tl >> 16) & 0x7FFF) + woy, int((stl >> 16) & 0x7FFF) });
        d.scissorX1 = std::min({ int(d.pitch), int(br & 0x7FFF) + wox, int(sbr & 0x7FFF) });
        d.scissorY1 = std::min({ 2048, int((br >> 16) & 0x7FFF) + woy, int((sbr >> 16) & 0x7FFF) });
        auto vtx = reg(XE_GPU_REG_PA_SU_VTX_CNTL);
        d.pixelCenter = (vtx & 1) ? 0.5f : 0.0f;
        auto sc = regAs<reg::PA_SU_SC_MODE_CNTL>(XE_GPU_REG_PA_SU_SC_MODE_CNTL);
        d.perspective = !sc.persp_corr_dis;
        d.cullFront = sc.cull_front; d.cullBack = sc.cull_back; d.frontCcw = !sc.face;
        d.interpolatorCount = std::min<uint32_t>(16, ps->registerCount ? ps->registerCount : 16);
        auto vte = regAs<reg::PA_CL_VTE_CNTL>(XE_GPU_REG_PA_CL_VTE_CNTL);
        d.xs = vte.vport_x_scale_ena ? regf(XE_GPU_REG_PA_CL_VPORT_XSCALE) : 1.0f;
        d.xo = vte.vport_x_offset_ena ? regf(XE_GPU_REG_PA_CL_VPORT_XOFFSET) : 0.0f;
        d.ys = vte.vport_y_scale_ena ? regf(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
        d.yo = vte.vport_y_offset_ena ? regf(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
        d.zs = vte.vport_z_scale_ena ? regf(XE_GPU_REG_PA_CL_VPORT_ZSCALE) : 1.0f;
        d.zo = vte.vport_z_offset_ena ? regf(XE_GPU_REG_PA_CL_VPORT_ZOFFSET) : 0.0f;
        d.addX = sc.vtx_window_offset_enable ? float(windowOffset.window_x_offset) : 0.0f;
        d.addY = sc.vtx_window_offset_enable ? float(windowOffset.window_y_offset) : 0.0f;

        // Vertices, run through the vertex shader once each (cached by index).
        bool is32 = initiator.index_size == xn::IndexFormat::kInt32;
        uint32_t endian = immediate ? 0 : (indexInfo >> 30);
        uint32_t indexOffset = reg(XE_GPU_REG_VGT_INDX_OFFSET);
        std::unordered_map<uint32_t, Vertex> cache;
        auto vertex = [&](uint32_t i) -> const Vertex& {
            uint32_t index;
            if (initiator.source_select == xn::SourceSelect::kAutoIndex) index = i;
            else if (immediate) index = readIndex(indexAddress, 0, is32, i);
            else index = readIndex(indexAddress, endian, is32, i);
            index += indexOffset;
            auto it = cache.find(index);
            if (it != cache.end()) return it->second;
            ShaderState s;
            s.ClearRegisters(vs->registerCount ? vs->registerCount : 1);
            s.r[0][0] = float(index);
            Run(*vs, vsEnv, s);
            Vertex v{};
            v.position = s.position;
            for (int k = 0; k < 16; k++) v.interpolators[k] = s.interpolators[k];
            // PA_CL_VTE_CNTL, as Xenia reads it: vtx_w0_fmt = the shader wrote W itself (else 1/W);
            // vtx_xy_fmt / vtx_z_fmt = the shader already divided XY / Z by W.
            float x = v.position[0], y = v.position[1], z = v.position[2], w = v.position[3];
            float realW = vte.vtx_w0_fmt ? w : (w != 0.0f ? 1.0f / w : 0.0f);
            v.cw = realW;
            v.cx = vte.vtx_xy_fmt ? x * realW : x;
            v.cy = vte.vtx_xy_fmt ? y * realW : y;
            v.cz = vte.vtx_z_fmt ? z * realW : z;
            v.valid = std::isfinite(v.cx) && std::isfinite(v.cy) && std::isfinite(v.cz) && std::isfinite(v.cw);
            project(d, v);
            return cache.emplace(index, v).first->second;
        };

        // Debug: one sample vertex per vertex/pixel shader pair, with its interpolators.
        {
            static std::mutex logLock;
            static std::unordered_map<uint64_t, bool> seen;
            uint64_t key = vs->hash * 31 + ps->hash;
            bool first;
            { std::lock_guard lock(logLock); first = seen.size() < 200 && seen.emplace(key, true).second; }
            if (first && count >= 3)
            {
                const Vertex& v0 = vertex(0);
                char text[600]; int n = std::snprintf(text, sizeof text, "render: draw vs %016llX ps %016llX prim %u, %u indices: pos %.3g %.3g %.3g %.3g -> screen %.1f %.1f %.3g;",
                    (unsigned long long)vs->hash, (unsigned long long)ps->hash, uint32_t(initiator.prim_type), count,
                    v0.position[0], v0.position[1], v0.position[2], v0.position[3], v0.sx, v0.sy, v0.sz);
                for (int k = 0; k < 4 && n < 560; k++)
                    n += std::snprintf(text + n, sizeof text - n, " o%d %.3g %.3g %.3g %.3g", k, v0.interpolators[k][0],
                                       v0.interpolators[k][1], v0.interpolators[k][2], v0.interpolators[k][3]);
                log("%s", text);
            }
        }

        auto emit = [&] {
        switch (initiator.prim_type)
        {
        case xn::PrimitiveType::kTriangleList:
            for (uint32_t i = 0; i + 2 < count; i += 3) rasterize(d, psEnv, *ps, vertex(i), vertex(i + 1), vertex(i + 2));
            break;
        case xn::PrimitiveType::kTriangleStrip:
            for (uint32_t i = 0; i + 2 < count; i++)
                if (i & 1) rasterize(d, psEnv, *ps, vertex(i + 1), vertex(i), vertex(i + 2));
                else rasterize(d, psEnv, *ps, vertex(i), vertex(i + 1), vertex(i + 2));
            break;
        case xn::PrimitiveType::kTriangleFan:
            for (uint32_t i = 1; i + 1 < count; i++) rasterize(d, psEnv, *ps, vertex(0), vertex(i), vertex(i + 1));
            break;
        case xn::PrimitiveType::kRectangleList:
            for (uint32_t i = 0; i + 2 < count; i += 3)
            {
                // Three corners of a rectangle; the fourth is v1 + v2 - v0 (parallelogram rule).
                Vertex a = vertex(i), b = vertex(i + 1), c = vertex(i + 2);
                Vertex e = c;
                e.cx = b.cx + c.cx - a.cx; e.cy = b.cy + c.cy - a.cy; e.cz = b.cz + c.cz - a.cz; e.cw = b.cw + c.cw - a.cw;
                project(d, e);
                for (int k = 0; k < 16; k++) for (int n = 0; n < 4; n++)
                    e.interpolators[k][n] = b.interpolators[k][n] + c.interpolators[k][n] - a.interpolators[k][n];
                DrawState noCull = d; noCull.cullFront = noCull.cullBack = false;
                rasterize(noCull, psEnv, *ps, a, b, c);
                rasterize(noCull, psEnv, *ps, b, e, c);
            }
            break;
        case xn::PrimitiveType::kQuadList:
            for (uint32_t i = 0; i + 3 < count; i += 4)
            {
                rasterize(d, psEnv, *ps, vertex(i), vertex(i + 1), vertex(i + 2));
                rasterize(d, psEnv, *ps, vertex(i), vertex(i + 2), vertex(i + 3));
            }
            break;
        default:
            break;  // points and lines: not drawn yet
        }
        };
        // Draws with many triangles: shade all vertices first, then let every worker run the whole draw
        // for its own band of rows (small triangles are otherwise drawn one after another on one thread).
        RowPool& pool = rowPool();
        int bandTop = std::max(0, d.scissorY0), bandBottom = std::min(d.scissorY1, 4096);
        if (count >= 48 && pool.Workers() > 1 && bandBottom - bandTop >= 64 && initiator.prim_type != xn::PrimitiveType::kRectangleList)
        {
            for (uint32_t i = 0; i < count; i++) vertex(i);
            int bands = std::min(pool.Workers() * 2, (bandBottom - bandTop) / 16);
            std::function<void(int)> job = [&](int band) {
                tlBandY0 = bandTop + (bandBottom - bandTop) * band / bands;
                tlBandY1 = bandTop + (bandBottom - bandTop) * (band + 1) / bands;
                tlInBand = true;
                emit();
                tlInBand = false; tlBandY0 = 0; tlBandY1 = 1 << 30;
            };
            pool.Run(bands, job);
        }
        else
            emit();
        gDrawsDone++;
    }

    void Present(uint32_t frontBufferAddress, uint32_t width, uint32_t height)
    {
        if (!Enabled()) return;
        bool drewThisFrame = gDrawingThisFrame;
        nextFrame(drewThisFrame);
        {
            static auto started = std::chrono::steady_clock::now();
            static int at = [] { const char* v = std::getenv("NFSC_CAPTURE_AT"); return v ? std::atoi(v) : -1; }();
            if (at >= 0 && drewThisFrame)
            {
                if (gCaptureState == 1) { gCaptureState = 2; log("capture: frame done (%d resolves)", gCaptureIndex); }
                else if (gCaptureState == 0 && std::chrono::steady_clock::now() - started >= std::chrono::seconds(at))
                {
                    gCaptureState = 1; gCaptureLastDraws = gDrawsDone.load();
                    log("capture: starting at %d s", at);
                }
            }
        }
        if (!drewThisFrame) return;
        auto it = gResolved.find(frontBufferAddress & 0x1FFFFFFF);
        static int warned = 0;
        if (it == gResolved.end())
        {
            if (warned++ < 5) log("render: nothing was resolved to the front buffer 0x%08X yet (%zu resolved surfaces)",
                                  frontBufferAddress, gResolved.size());
            return;
        }
        const Image& image = it->second;
        uint32_t w = std::min(width ? width : image.width, image.width), h = std::min(height ? height : image.height, image.height);
        window::Show(image.rgba.data(), w, h, image.width);

        // Every 2 seconds, keep the frame as a BMP in nfsc-data/frames (latest.bmp and a numbered copy).
        static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static int saved = 0;
        auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(2)) return;
        last = now;
        auto dir = files::FramesDir();
        if (dir.empty()) return;  // not a test run
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        char name[32];
        std::snprintf(name, sizeof name, "frame_%03d.bmp", saved++ % 50);
        for (auto path : { dir / name, dir / "latest.bmp" }) writeBmp(path, image.rgba.data(), w, h, image.width);
        log("render: frame saved (%u x %u); %llu frames drawn, %llu skipped; %llu draws, %llu pixels, %llu resolves, %zu shaders; last drawn frame took %.0f ms", w, h,
            (unsigned long long)gFramesDrawn.load(), (unsigned long long)gFramesSkipped.load(),
            (unsigned long long)gDrawsDone.load(), (unsigned long long)gPixels.load(), (unsigned long long)gResolves.load(), gPrograms.size(), gLastFrameMs);
    }

    void SaveGuestFrontBuffer(uint32_t physicalAddress, uint32_t width, uint32_t height, uint32_t format)
    {
        // Shown in the window up to 30 times a second; saved as a BMP every 2 seconds.
        static auto lastShown = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static uint64_t saved = 0;
        auto now = std::chrono::steady_clock::now();
        if (now - lastShown < std::chrono::milliseconds(33) || !width || !height || width > 4096 || height > 4096) return;
        lastShown = now;
        bool save = now - last >= std::chrono::seconds(10);
        if (save) last = now;
        uint32_t pitch = (width + 31) & ~31u;
        static std::vector<uint32_t> rgba;  // reused: 15 MB a frame at 1440p
        rgba.resize(size_t(width) * height);
        const uint32_t guestBase = 0xA0000000u + (physicalAddress & 0x1FFFFFFF);
        for (uint32_t y = 0; y < height; y++)
            for (uint32_t x = 0; x < width; x++)
            {
                uint32_t v = guest::load32(guestBase + uint32_t(xe::gpu::texture_address::Tiled2D(x, y, pitch, 2)));
                uint32_t r, g, b;
                if (format == 6)
                {
                    // k_8_8_8_8: A8R8G8B8 as the CPU reads it.
                    r = (v >> 16) & 0xFF; g = (v >> 8) & 0xFF; b = v & 0xFF;
                }
                else
                {
                    // k_2_10_10_10 (and its AS_16_16_16_16 form): R in the low 10 bits, then G, B, A2.
                    r = (v & 0x3FF) >> 2; g = ((v >> 10) & 0x3FF) >> 2; b = ((v >> 20) & 0x3FF) >> 2;
                }
                rgba[size_t(y) * width + x] = r | (g << 8) | (b << 16) | 0xFF000000u;
            }
        window::Show(rgba.data(), width, height, width);
        if (!save) return;
        auto dir = files::FramesDir();
        if (dir.empty()) return;  // not a test run
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        writeBmp(dir / "latest.bmp", rgba.data(), width, height, width);
        if (saved++ % 15 == 0) log("render: d3d12 front buffer saved (%u x %u, format %u, at 0x%08X)", width, height, format, physicalAddress);
    }

    void ShowHostFrame(const void* data, uint32_t width, uint32_t height, uint32_t pitchBytes, uint32_t dxgiFormat)
    {
        // The D3D12 renderer's swap texture, read back (one frame late). Shown and saved like the
        // guest front buffer above.
        static auto lastShown = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static uint64_t saved = 0;
        auto now = std::chrono::steady_clock::now();
        if (now - lastShown < std::chrono::milliseconds(16) || !width || !height || width > 8192 || height > 8192) return;
        lastShown = now;
        bool save = now - last >= std::chrono::seconds(2);
        if (save) last = now;
        // Bit 8: the texture's view swaps red and blue (the front buffer's guest swizzle).
        bool swapRB = (dxgiFormat & 0x100) != 0;
        dxgiFormat &= 0xFF;
        static uint32_t loggedFormat = ~0u;
        if (loggedFormat != ((dxgiFormat << 1) | uint32_t(swapRB)))
        {
            loggedFormat = (dxgiFormat << 1) | uint32_t(swapRB);
            log("render: host frame %ux%u, DXGI format %u, red/blue swap %s", width, height, dxgiFormat, swapRB ? "yes" : "no");
        }
        std::vector<uint32_t> rgba(size_t(width) * height);
        for (uint32_t y = 0; y < height; y++)
        {
            auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data) + size_t(y) * pitchBytes);
            for (uint32_t x = 0; x < width; x++)
            {
                uint32_t v = row[x], r, g, b;
                if (dxgiFormat == 24 || dxgiFormat == 23 || dxgiFormat == 25)
                {
                    // R10G10B10A2.
                    r = (v & 0x3FF) >> 2; g = ((v >> 10) & 0x3FF) >> 2; b = ((v >> 20) & 0x3FF) >> 2;
                }
                else if (dxgiFormat >= 87 && dxgiFormat <= 93)
                {
                    // B8G8R8A8 / B8G8R8X8.
                    b = v & 0xFF; g = (v >> 8) & 0xFF; r = (v >> 16) & 0xFF;
                }
                else
                {
                    // R8G8B8A8.
                    r = v & 0xFF; g = (v >> 8) & 0xFF; b = (v >> 16) & 0xFF;
                }
                if (swapRB) std::swap(r, b);
                rgba[size_t(y) * width + x] = r | (g << 8) | (b << 16) | 0xFF000000u;
            }
        }
        window::Show(rgba.data(), width, height, width);
        // NFSC_SHOT_TIMES=420,424,...: also keep the frame as shot_SSS.bmp at those seconds of the run
        // (for checking menus driven by NFSC_AUTO_INPUT).
        {
            static const std::vector<int> shotTimes = [] {
                std::vector<int> times;
                if (const char* e = std::getenv("NFSC_SHOT_TIMES"))
                    for (const char* p = e; *p;)
                    {
                        times.push_back(std::atoi(p));
                        while (*p && *p != ',') p++;
                        if (*p == ',') p++;
                    }
                return times;
            }();
            static size_t nextShot = 0;
            double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - gProcessStart).count();
            if (nextShot < shotTimes.size() && t >= shotTimes[nextShot])
            {
                while (nextShot < shotTimes.size() && shotTimes[nextShot] <= t) nextShot++;
                auto shotDir = files::FramesDir();
                if (shotDir.empty()) shotDir = files::DataDir() / "frames";
                std::error_code shotEc;
                std::filesystem::create_directories(shotDir, shotEc);
                char name[32];
                std::snprintf(name, sizeof name, "shot_%03d.bmp", int(t));
                {
                    // The picture as shown, with the VIDEO ADVANCED page drawn on it, when that has anything.
                    char ui[48];
                    std::snprintf(ui, sizeof ui, "ui_%03d.bmp", int(t));
                    window::RequestCapture((shotDir / ui).string());
                }
                writeBmp(shotDir / name, rgba.data(), width, height, width);
            }
        }
        // NFSC_SHOT_BURST=20:90,45:90: keep every frame for N frames from second S (half size, in memory),
        // then write them as burst_S_NNN.bmp with burst_S.txt (each frame's time in ms), for checking
        // frame pacing and order (video playback, camera shake).
        {
            struct Burst { int at, count; std::vector<std::vector<uint32_t>> frames; std::vector<double> times; bool done = false; };
            static std::vector<Burst> bursts = [] {
                std::vector<Burst> out;
                if (const char* e = std::getenv("NFSC_SHOT_BURST"))
                    for (const char* p = e; *p;)
                    {
                        Burst b{ std::atoi(p), 60 };
                        while (*p && *p != ':' && *p != ',') p++;
                        if (*p == ':') { b.count = std::atoi(++p); while (*p && *p != ',') p++; }
                        if (*p == ',') p++;
                        out.push_back(std::move(b));
                    }
                return out;
            }();
            double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - gProcessStart).count();
            for (auto& b : bursts)
            {
                if (b.done || t < b.at) continue;
                uint32_t hw = width / 2, hh = height / 2;
                std::vector<uint32_t> half(size_t(hw) * hh);
                for (uint32_t y = 0; y < hh; y++)
                    for (uint32_t x = 0; x < hw; x++) half[size_t(y) * hw + x] = rgba[size_t(y * 2) * width + x * 2];
                b.frames.push_back(std::move(half));
                b.times.push_back(t * 1000.0);
                if (int(b.frames.size()) >= b.count)
                {
                    b.done = true;
                    auto burstDir = files::FramesDir();
                    if (burstDir.empty()) burstDir = files::DataDir() / "frames";
                    std::error_code burstEc;
                    std::filesystem::create_directories(burstDir, burstEc);
                    char name[48];
                    std::snprintf(name, sizeof name, "burst_%d.txt", b.at);
                    std::FILE* f = std::fopen((burstDir / name).string().c_str(), "w");
                    for (size_t i = 0; i < b.frames.size(); i++)
                    {
                        std::snprintf(name, sizeof name, "burst_%d_%03zu.bmp", b.at, i);
                        writeBmp(burstDir / name, b.frames[i].data(), hw, hh, hw);
                        if (f) std::fprintf(f, "%zu %.2f\n", i, b.times[i]);
                    }
                    if (f) std::fclose(f);
                    log("render: burst at %d s written (%zu frames)", b.at, b.frames.size());
                    b.frames.clear();
                }
            }
        }
        // A photo asked for with F12 or LB + Y (kernel/xam_imports.cpp).
        if (nfsc::input::gPhotoRequest.exchange(false))
        {
            auto photoDir = files::PhotosDir();
            std::error_code photoEc;
            std::filesystem::create_directories(photoDir, photoEc);
            std::time_t now = std::time(nullptr);
            std::tm tm{};
#if defined(_WIN32)
            localtime_s(&tm, &now);
#else
            localtime_r(&now, &tm);
#endif
            char stamp[32];
            std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &tm);
            // "NFS Carbon 2026-12-26 14-05-09.png" (", 2" etc. for more in the same second).
            auto pathFor = [&](int n, const char* ext) {
                char name[96];
                if (n < 2) std::snprintf(name, sizeof name, "NFS Carbon %s.%s", stamp, ext);
                else std::snprintf(name, sizeof name, "NFS Carbon %s %d.%s", stamp, n, ext);
                return photoDir / name;
            };
            auto path = pathFor(1, "png");
            for (int n = 2; std::filesystem::exists(path, photoEc) && n < 100; n++) path = pathFor(n, "png");
            if (!writePng(path, rgba.data(), width, height))
            {
                path.replace_extension(".bmp");
                writeBmp(path, rgba.data(), width, height, width);
            }
            log("photo: saved %s", path.string().c_str());
        }
        if (!save) return;
        auto dir = files::FramesDir();
        if (dir.empty()) return;  // not a test run
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        writeBmp(dir / "latest.bmp", rgba.data(), width, height, width);
        if (saved++ % 15 == 0) log("render: d3d12 swap texture saved (%u x %u, DXGI format %u)", width, height, dxgiFormat);
    }
}
