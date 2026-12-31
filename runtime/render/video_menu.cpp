#include "video_menu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "settings.h"
#include "../kernel/tuning.h"
#include "window.h"
#include "../log.h"

namespace nfsc::videomenu
{
    namespace
    {
        enum : uint16_t
        {
            kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
            kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000,
        };

        std::mutex gLock;
        bool gVisible = false;
        std::atomic<bool> gOnVideoPage{ false };
        int gSel = 0;
        uint16_t gPrev = 0;        // buttons (with the stick as d-pad) at the last poll
        uint16_t gSwallow = 0;     // buttons held when the page closed: kept from the game until released
        bool gPrevF10 = false;
        bool gPrevF9 = false;
        // The TUNING page.
        bool gTuning = false;
        int gTSel = 0, gTTop = 0;
        constexpr int kTuneRows = 9;
        std::chrono::steady_clock::time_point gRepeatAt;

        struct Row
        {
            const char* label;
            const char* help;
            bool restart;  // applies on the next start
        };
        const Row kRows[] = {
            { "RESOLUTION", "Renders the game at a higher resolution for a sharper picture. On a 1080p screen, 1440p is scaled down for a sharper picture.", true },
            { "TEXTURE FILTERING", "Keeps road and building textures sharp at an angle (anisotropic filtering).", true },
            { "ANTI-ALIASING", "Smooths jagged edges (FXAA). High smooths more, but softens the picture a little.", false },
            { "FRAME RATE", "The game's frame rate cap. 120 FPS needs a 120 Hz display to look smooth. Cutscene videos always play at 30 FPS.", false },
            { "DISPLAY MODE", "Borderless fullscreen on this monitor, or a window. Alt + Enter also switches.", false },
            { "SCALING", "How the picture is resized to the window: Smooth blends pixels, Sharp keeps them crisp.", false },
        };
        constexpr int kRowCount = int(sizeof(kRows) / sizeof(kRows[0]));
        const int kAnisoValues[] = { -1, 0, 2, 3, 4, 5 };

        std::string valueText(const settings::Graphics& g, int row)
        {
            switch (row)
            {
            case 0: return g.resolutionScale == 1 ? "720p (Original)" : g.resolutionScale == 2 ? "1440p (2x)" : "2160p (3x)";
            case 1:
                switch (g.anisotropic)
                {
                case -1: return "Original";
                case 0: return "Off";
                case 1: return "1x";
                case 2: return "2x";
                case 3: return "4x";
                case 4: return "8x";
                default: return "16x";
                }
            case 2: return g.antiAliasing == 0 ? "Off" : g.antiAliasing == 1 ? "FXAA" : "FXAA (High)";
            case 3: return g.fpsCap == 30 ? "30 FPS" : g.fpsCap == 120 ? "120 FPS" : "60 FPS";
            case 4: return g.fullscreen ? "Fullscreen" : "Windowed";
            default: return g.sharpScaling ? "Sharp" : "Smooth";
            }
        }

        void change(settings::Graphics& g, int row, int dir)
        {
            switch (row)
            {
            case 0: g.resolutionScale = std::max(1, std::min(3, g.resolutionScale + dir)); break;
            case 1:
            {
                int i = 0;
                for (int k = 0; k < 6; k++) if (kAnisoValues[k] == g.anisotropic) i = k;
                i = std::max(0, std::min(5, i + dir));
                g.anisotropic = kAnisoValues[i];
                break;
            }
            case 2: g.antiAliasing = std::max(0, std::min(2, g.antiAliasing + dir)); break;
            case 3: g.fpsCap = dir > 0 ? (g.fpsCap >= 60 ? 120 : 60) : (g.fpsCap <= 60 ? 30 : 60); break;
            case 4: g.fullscreen = dir > 0; break;
            default: g.sharpScaling = dir > 0; break;
            }
        }

        bool needsRestart(const settings::Graphics& g)
        {
            settings::Graphics s = settings::AtStart();
            return g.resolutionScale != s.resolutionScale || g.anisotropic != s.anisotropic;
        }
    }

    bool Visible() { std::lock_guard l(gLock); return gVisible || gTuning; }

    namespace
    {
        // The game's Options > Video title ("VIDEO" between its stars) as white pixels, at 1280x720 from
        // (410, 118): the page is recognised from the picture, since all the menu screens stay loaded.
        const char* const kVideoTitle[] = {
            ".....................................................................................................................",
            ".....................................................................................................................",
            ".....................................................................................................................",
            "................###..........###.....###.....######...##.........######...######.......####...####...................",
            "................###..........###.....###.....######...###........######...######......#####..######..................",
            "................###..........###.....###.....###......####.......###.................###........####.................",
            "................###..........###.....###.....##........####......##..................###.........###.................",
            "................###..........###.....###.....##.........####.....##..................##...........##.................",
            "................###..........###.....###.....##..........###.....##..................##...........##.................",
            ".......#........###..........###.....###.....##...........##.....##..................##...........##.........#.......",
            ".......##.......###..........###.....###.....##...........##.....##..................##...........##.........#.......",
            ".......##........##.........###......###.....##...........##.....######...###........##...........##.........##......",
            "....########.....###........###......###.....##...........##.....######...###........##...........##......#######....",
            ".....#####.......###........###......###.....##...........##.....######...###........##...........##.......#####.....",
            "......####........##.......###.......###.....##...........##.....##..................##...........##.......####......",
            ".....#####........###......###.......###.....##...........##.....##..................##...........##.......#####.....",
            ".....#...#.........##......###.......###.....##...........##.....##..................##...........##.......#...#.....",
            "...................###....###........###.....##..........###.....##..................##...........##.................",
            "...................###....###........###.....##........####......##..................##...........##.................",
            "....................##....##.........###.....##........###.......##..................###.........###.................",
            "....................##...###.........###.....###......###........###.................####.......###..................",
            ".....................##..##..........###.....######...##.........######...######......#####...####...................",
            ".....................#...##..........###.....######...#..........######...######.......####..####....................",
            ".....................................................................................................................",
            ".....................................................................................................................",
            "....................................................................................................................."
        };
        constexpr int kTitleX = 410, kTitleY = 118;

        // The Customization > Performance page's title (*PERFORMANCE*), the same way, from (410, 86).
        const char* const kPerformanceTitle[] = {
            "................................................................................................................................................................................................................................................................................",
            "................................................................................................................................................................................................................................................................................",
            ".......######....####........#######...#######......######...####.........######....#######........####...####.........######....###...........##....#...###...##..........####...####...........####....####..........#####...####........#######...#######....................",
            ".......#######...#####.......#######...#######.....#######...######.......#######...#######......######...#####.......#######...######........###...########...###........#####...#####.........#####....#####........######...#####.......#######...#######....................",
            ".......######....######......#######...#######.....#######...#######......######....#######......######...######......#######....######......####....#######...####......######...######.......######....######......#######...######......#######...#######....................",
            "......####..........####.....###...................####.........####......###...................####.........####.....####..........###......####....######.....###.....####.........####.....####..........###......####.........####.....###..................................",
            "......###............###.....###...................###...........####.....##....................###...........###.....###...........####.....###......####......####....###...........###.....####..........####.....###...........###.....###..................................",
            "......###............###.....###...................###...........####.....##....................###...........###.....###...........####.....###.......###.......##.....###...........###.....###............###.....###...................###..................................",
            "......###............###.....###...................###..........####......##....................###...........###.....###..........####......##........###.......###....###............##.....###............###.....##....................###..................................",
            "......###............###.....###...................###.........#####......##....................###...........###.....###.........#####......##........###.......###....###............##.....###............###.....##....................###..................................",
            "......###............###.....###...................###........#####.......##....................###...........###.....###........#####.......##........###.......###....###...........###.....###............###.....##....................###........................#.........",
            "......###............###.....###...................####.......####........###...................###............##.....####.......####........##........###.......###....###...........###.....###............###.....##....................###........................##........",
            "......###............###.....#######...###.........#######...####.........######....###.........###............##.....#######...####.........##........###.......###....#######...#######.....###............###.....##....................#######...####............####.......",
            "#.....####..........####.....#######...####........#######...###..........#######...###.........###............##.....#######...###..........##........###.......###....#######...#######.....###............###.....##....................#######...####..........#######......",
            "......####.........####......#######...###.........#######...####.........######....###.........###............##.....#######...####.........##........###.......###....#######...#######.....###............###.....##....................#######...###............######......",
            "......########...######......###...................###.......####.........###...................###............##.....###........###.........##........##........###....###...........###.....###............###.....##....................###......................#####.......",
            "......########...#####.......###...................###........####........##....................###............##.....###........####........##........##........###....###...........###.....###............###.....##....................###......................#####.......",
            "......######.................###...................###.........####.......##....................###...........###.....###.........####.......##..................###....###...........###.....###............###.....##....................###......................#...........",
            "......####...................###...................###..........####......##....................###...........###.....###..........####......##..................###....###...........###.....###............###.....##....................###..................................",
            "......###....................###...................###...........####.....##....................###...........###.....###...........####.....##..................###....###...........###.....###............###.....##....................###..................................",
            "......###....................###...................###............###.....##....................###...........###.....###............###.....##..................###....###............##.....###............###.....###...........###.....###..................................",
            "......###....................###...................###............###.....##....................####..........###.....###............###.....##..................###....###............##.....###............###.....####.........####.....###..................................",
            "......###....................######....######......###............###.....##.....................#####....######......###............###.....##..................###....###............##.....###............###.....######....######......######....#######....................",
            "......###....................#######...#######.....###............###.....##......................#####...#####.......###............###.....##..................##.....###............##.....###............###......######...#####.......#######...#######....................",
            "......###....................#######...#######.....###............##......##.......................####...####........###............###.....##..................###....###............##.....###............###.......#####...####........#######...#######....................",
        };
        constexpr int kPerfX = 410, kPerfY = 86;
        std::atomic<bool> gOnPerformancePage{ false };

        // How many of a title's pixels differ from the frame, as a share of all (1.0 if off screen).
        double titleMismatch(const char* const* rows, int count, int x0, int y0, const uint32_t* rgba, uint32_t width,
                             uint32_t height, uint32_t stride)
        {
            int cols = int(std::strlen(rows[0]));
            double sx = width / 1280.0, sy = height / 720.0;
            int total = 0, wrong = 0;
            for (int y = 0; y < count; y++)
                for (int x = 0; x < cols; x++)
                {
                    uint32_t px = uint32_t((x0 + x + 0.5) * sx), py = uint32_t((y0 + y + 0.5) * sy);
                    if (px >= width || py >= height) return 1.0;
                    uint32_t p = rgba[size_t(py) * stride + px];
                    int r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
                    bool white = std::min(r, std::min(g, b)) > 170;
                    total++;
                    if (white != (rows[y][x] == '#')) wrong++;
                }
            return total ? double(wrong) / total : 1.0;
        }
    }

    void DetectVideoPage(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride)
    {
        int rows = int(sizeof(kVideoTitle) / sizeof(kVideoTitle[0]));
        int cols = int(std::strlen(kVideoTitle[0]));
        double sx = width / 1280.0, sy = height / 720.0;
        int total = 0, wrong = 0;
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < cols; x++)
            {
                uint32_t px = uint32_t((kTitleX + x + 0.5) * sx), py = uint32_t((kTitleY + y + 0.5) * sy);
                if (px >= width || py >= height) return;
                uint32_t p = rgba[size_t(py) * stride + px];
                int r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
                bool white = std::min(r, std::min(g, b)) > 170;
                total++;
                if (white != (kVideoTitle[y][x] == '#')) wrong++;
            }
        bool on = wrong * 100 < total * 6;
        if (on != gOnVideoPage.load()) log("video menu: game's Video page %s", on ? "shown" : "left");
        gOnVideoPage = on;
        // Shown as soon as the title is mostly there (it fades in), left only once it is clearly gone.
        double perfWrong = titleMismatch(kPerformanceTitle, int(sizeof(kPerformanceTitle) / sizeof(kPerformanceTitle[0])),
                                         kPerfX, kPerfY, rgba, width, height, stride);
        bool perf = gOnPerformancePage.load() ? perfWrong < 0.2 : perfWrong < 0.12;
        if (perf != gOnPerformancePage.load()) log("tuning page: game's Performance page %s", perf ? "shown" : "left");
        gOnPerformancePage = perf;
    }
    void SetOnVideoPage(bool on) { gOnVideoPage = on; }
    bool OnVideoPage() { return gOnVideoPage; }
    // Only the pages themselves go through the window's (slow, software) drawing; the one-line prompts on the
    // game's Video and Performance pages are drawn over the game by render/name_tags.cpp (PromptWanted), so
    // those pages keep the game's own fast presentation.
    bool WantsDraw() { return Visible(); }
    bool PromptWanted(char& letter, std::string& action, float& x720, float& y720)
    {
        if (Visible()) return false;
        if (gOnPerformancePage) { letter = 'Y'; action = "Tuning"; x720 = 1064; y720 = 641; return true; }
        if (gOnVideoPage) { letter = 'X'; action = "Advanced"; x720 = 628; y720 = 641; return true; }
        return false;
    }
    // Changes each time the page should be drawn again (a key press, the page opening or closing).
    std::atomic<uint32_t> gVersion{ 0 };
    uint32_t Version() { return gVersion.load(); }

    namespace { void drawTuning(HDC dc, uint32_t* bits, int width, int height); }

    bool FilterPad(uint16_t& buttons, int16_t lx, int16_t ly, bool f10Down, bool f9Down)
    {
        static uint16_t lastButtons = 0;
        static bool lastF9 = false, lastF10 = false;
        if (buttons != lastButtons || f9Down != lastF9 || f10Down != lastF10) gVersion++;
        lastButtons = buttons;
        lastF9 = f9Down;
        lastF10 = f10Down;
        std::lock_guard l(gLock);
        bool f9 = f9Down && !gPrevF9;
        gPrevF9 = f9Down;
        uint16_t now = buttons;
        // The left stick works as the d-pad.
        if (ly > 16000) now |= kUp;
        if (ly < -16000) now |= kDown;
        if (lx < -16000) now |= kLeft;
        if (lx > 16000) now |= kRight;
        uint16_t pressed = uint16_t(now & ~gPrev);
        bool f10 = f10Down && !gPrevF10;
        gPrevF10 = f10Down;
        // Held d-pad repeats: after 400 ms, then every 110 ms.
        auto t = std::chrono::steady_clock::now();
        uint16_t dirs = now & (kUp | kDown | kLeft | kRight);
        if (pressed & dirs) gRepeatAt = t + std::chrono::milliseconds(400);
        else if (dirs && t >= gRepeatAt) { pressed |= dirs; gRepeatAt = t + std::chrono::milliseconds(110); }
        gPrev = now;

        if (gTuning)
        {
            int n = tuning::Count();
            if (pressed & kUp) gTSel = (gTSel + n - 1) % n;
            if (pressed & kDown) gTSel = (gTSel + 1) % n;
            if (gTSel < gTTop) gTTop = gTSel;
            if (gTSel >= gTTop + kTuneRows) gTTop = gTSel - kTuneRows + 1;
            if (pressed & (kLeft | kRight))
            {
                const auto& sl = tuning::Get(gTSel);
                tuning::SetValue(gTSel, tuning::Value(gTSel) + ((pressed & kRight) ? sl.step : -sl.step));
            }
            if (pressed & kX) tuning::SetValue(gTSel, tuning::Get(gTSel).def);
            if (pressed & kY) tuning::ResetAll();
            if ((pressed & (kB | kStart)) || f9)
            {
                gTuning = false;
                gSwallow = buttons;
                tuning::Save();
                log("tuning page: closed");
            }
            buttons = 0;
            return true;
        }
        if (!gVisible && (f9 || ((now & kBack) && (pressed & kX)) || (gOnPerformancePage && (pressed & kY))))
        {
            gTuning = true;
            buttons = 0;
            log("tuning page: opened");
            return true;
        }
        if (!gVisible)
        {
            gSwallow &= buttons;  // released buttons go back to the game
            if (f10 || (gOnVideoPage && (pressed & kX)))
            {
                gVisible = true;
                gSel = 0;
                buttons = 0;
                log("video menu: opened");
                return true;
            }
            buttons &= uint16_t(~gSwallow);
            return false;
        }

        settings::Graphics g = settings::Get();
        bool changed = false;
        if (pressed & kUp) gSel = (gSel + kRowCount - 1) % kRowCount;
        if (pressed & kDown) gSel = (gSel + 1) % kRowCount;
        if (pressed & (kLeft | kRight))
        {
            settings::Graphics before = g;
            change(g, gSel, (pressed & kRight) ? 1 : -1);
            changed = before.resolutionScale != g.resolutionScale || before.anisotropic != g.anisotropic ||
                      before.fpsCap != g.fpsCap || before.fullscreen != g.fullscreen || before.sharpScaling != g.sharpScaling ||
                      before.antiAliasing != g.antiAliasing;
        }
        if (pressed & kY) { g = settings::Defaults(); changed = true; }
        if (changed)
        {
            settings::Set(g);
            render::window::SettingsChanged();
        }
        if ((pressed & (kB | kStart)) || f10)
        {
            gVisible = false;
            gSwallow = buttons;  // e.g. B: the game would otherwise see it and leave its Video page too
            log("video menu: closed (resolution x%d, anisotropic %d, %d fps, %s, %s)", g.resolutionScale, g.anisotropic,
                g.fpsCap, g.fullscreen ? "fullscreen" : "windowed", g.sharpScaling ? "sharp" : "smooth");
        }
        buttons = 0;
        return true;
    }

#if defined(_WIN32)
    namespace
    {
        struct Fonts
        {
            int height = 0;
            HFONT title = nullptr, row = nullptr, small = nullptr, prompt = nullptr, glyph = nullptr;
        } gFonts;

        HFONT makeFont(int px, int weight, bool italic, const wchar_t* face)
        {
            return CreateFontW(-px, 0, 0, 0, weight, italic, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                               ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        }

        void ensureFonts(int height)
        {
            if (gFonts.height == height) return;
            for (HFONT f : { gFonts.title, gFonts.row, gFonts.small, gFonts.prompt, gFonts.glyph })
                if (f) DeleteObject(f);
            double s = height / 720.0;
            // Bahnschrift's condensed cuts are close to Carbon's interface type (Windows 10 and later).
            gFonts.title = makeFont(int(31 * s), FW_BOLD, true, L"Bahnschrift SemiBold Condensed");
            gFonts.row = makeFont(int(22 * s), FW_SEMIBOLD, false, L"Bahnschrift SemiBold SemiConden");
            gFonts.small = makeFont(int(18 * s), FW_NORMAL, false, L"Bahnschrift SemiCondensed");
            gFonts.prompt = makeFont(int(20 * s), FW_NORMAL, false, L"Bahnschrift SemiCondensed");
            gFonts.glyph = makeFont(int(19 * s), FW_BOLD, false, L"Bahnschrift");
            gFonts.height = height;
        }

        // Pixel helpers on the 0x00RRGGBB frame.
        struct Canvas
        {
            uint32_t* bits;
            int w, h;
            void blend(int x0, int y0, int x1, int y1, uint32_t rgb, float a0, float a1 = -1)
            {
                if (a1 < 0) a1 = a0;
                x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(w, x1); y1 = std::min(h, y1);
                float r = float((rgb >> 16) & 0xFF), g = float((rgb >> 8) & 0xFF), b = float(rgb & 0xFF);
                for (int x = x0; x < x1; x++)
                {
                    float a = x1 - x0 > 1 ? a0 + (a1 - a0) * float(x - x0) / float(x1 - x0 - 1) : a0;
                    for (int y = y0; y < y1; y++)
                    {
                        uint32_t& p = bits[size_t(y) * w + x];
                        float pr = float((p >> 16) & 0xFF), pg = float((p >> 8) & 0xFF), pb = float(p & 0xFF);
                        p = (uint32_t(pr + (r - pr) * a) << 16) | (uint32_t(pg + (g - pg) * a) << 8) | uint32_t(pb + (b - pb) * a);
                    }
                }
            }
        };

        void text(HDC dc, HFONT font, int x, int y, COLORREF color, const std::string& s, UINT align = DT_LEFT)
        {
            SelectObject(dc, font);
            SetTextColor(dc, color);
            RECT r{ x - 2000, y - 200, x + 2000, y + 200 };
            if (align == DT_LEFT) r.left = x;
            if (align == DT_RIGHT) r.right = x;
            std::wstring w(s.begin(), s.end());
            DrawTextW(dc, w.c_str(), int(w.size()), &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }

        int textWidth(HDC dc, HFONT font, const std::string& s)
        {
            SelectObject(dc, font);
            std::wstring w(s.begin(), s.end());
            SIZE sz{};
            GetTextExtentPoint32W(dc, w.c_str(), int(w.size()), &sz);
            return sz.cx;
        }

        // A button prompt like the game's: a thick white ring with a dark edge and dark inside, a bold
        // letter, then the action in light grey with a soft shadow. Slots are 186 px apart (at 720p).
        int prompt(HDC dc, Canvas& c, double s, int x, int y, const char* button, const char* action)
        {
            GdiFlush();  // the pixels are written directly below
            float ro = float(16.0 * s), ri = float(12.5 * s), edge = float(1.6 * s);
            int box = int(ro + edge + 2);
            for (int py = y - box; py <= y + box; py++)
                for (int px = x - box; px <= x + box; px++)
                {
                    if (px < 0 || py < 0 || px >= c.w || py >= c.h) continue;
                    float d = std::sqrt(float((px - x) * (px - x) + (py - y) * (py - y)));
                    auto cover = [](float v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : v; };
                    // dark outline just outside the ring, the white ring, and the dark disc inside
                    float outline = cover(ro + edge - d + 0.5f) * cover(d - (ro - 0.5f) + 0.5f);
                    float ring = cover(ro - d + 0.5f) * cover(d - ri + 0.5f);
                    float inside = cover(ri - d + 0.5f);
                    if (outline > 0) c.blend(px, py, px + 1, py + 1, 0x08090C, 0.75f * outline);
                    if (inside > 0) c.blend(px, py, px + 1, py + 1, 0x14161B, 0.85f * inside);
                    if (ring > 0) c.blend(px, py, px + 1, py + 1, 0xF4F4F4, ring);
                }
            text(dc, gFonts.glyph, x, y, RGB(246, 246, 246), button, DT_CENTER);
            int tx = x + int(ro + 7 * s);
            text(dc, gFonts.prompt, tx + std::max(1, int(1.5 * s)), y + std::max(1, int(1.5 * s)), RGB(8, 8, 10), action);
            text(dc, gFonts.prompt, tx, y, RGB(186, 186, 190), action);
            return x + int(186 * s);
        }

        void star(HDC dc, int cx, int cy, int r, COLORREF color)
        {
            POINT pts[10];
            for (int i = 0; i < 10; i++)
            {
                double a = -3.14159265 / 2 + i * 3.14159265 / 5;
                double rr = (i % 2) ? r * 0.45 : r;
                pts[i] = { LONG(cx + rr * std::cos(a)), LONG(cy + rr * std::sin(a)) };
            }
            HBRUSH brush = CreateSolidBrush(color);
            HPEN pen = CreatePen(PS_SOLID, 1, color);
            HGDIOBJ ob = SelectObject(dc, brush), op = SelectObject(dc, pen);
            Polygon(dc, pts, 10);
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(brush); DeleteObject(pen);
        }

        void arrow(HDC dc, int cx, int cy, int size, bool right, COLORREF color, int thickness)
        {
            HPEN pen = CreatePen(PS_SOLID, thickness, color);
            HGDIOBJ op = SelectObject(dc, pen);
            int d = right ? 1 : -1;
            MoveToEx(dc, cx - d * size / 2, cy - size, nullptr);
            LineTo(dc, cx + d * size / 2, cy);
            LineTo(dc, cx - d * size / 2, cy + size);
            SelectObject(dc, op);
            DeleteObject(pen);
        }
    }

    void Draw(HDC dc, uint32_t* bits, int width, int height)
    {
        bool visible;
        int sel;
        bool tuningPage;
        {
            std::lock_guard l(gLock);
            visible = gVisible;
            sel = gSel;
            tuningPage = gTuning;
        }
        if (tuningPage)
        {
            drawTuning(dc, bits, width, height);
            return;
        }
        // Laid out like the game's Options > Video page, in 1280x720 units (centred if not 16:9).
        double s = height / 720.0;
        int ox = int((width - 1280 * s) / 2);
        auto X = [&](double v) { return ox + int(v * s); };
        auto Y = [&](double v) { return int(v * s); };
        ensureFonts(height);
        SetBkMode(dc, TRANSPARENT);
        Canvas c{ bits, width, height };
        const COLORREF yellow = RGB(236, 224, 24), white = RGB(240, 240, 240), grey = RGB(178, 178, 184);

        if (!visible)
        {
            // The game's Video page: one more prompt after its (B) Done and (Y) Defaults.
            if (gOnVideoPage) prompt(dc, c, s, X(628), Y(641), "X", "Advanced");
            // The Performance page: after its (B) Done, (A) Add to Cart, (X) Optimize, (LB) Photo Mode.
            else if (gOnPerformancePage)
            {
                c.blend(X(1046), Y(624), X(1180), Y(658), 0x000000, 0.75f, 0.0f);
                prompt(dc, c, s, X(1064), Y(641), "Y", "Tuning");
            }
            return;
        }

        settings::Graphics g = settings::Get();
        // Cover the game's page (its Brightness row) and dim the scene a little, as its pages do.
        c.blend(0, 0, width, height, 0x000000, 0.25f);
        c.blend(X(200), Y(168), X(262), Y(612), 0x06080A, 0.0f, 0.96f);
        c.blend(X(262), Y(168), X(700), Y(612), 0x06080A, 0.96f);
        c.blend(X(700), Y(168), X(1000), Y(612), 0x06080A, 0.96f, 0.0f);
        c.blend(0, Y(618), width, Y(664), 0x000000, 0.97f);

        // Title bar: dark band with dotted teal edges, the star, *VIDEO ADVANCED*.
        c.blend(X(300), Y(106), X(980), Y(150), 0x0A0E12, 0.75f, 0.2f);
        for (int x = 300; x < 980; x += 7)
        {
            float a = 0.9f * (1.0f - float(x - 300) / 700.0f);
            c.blend(X(x), Y(104), X(x + 3), Y(106), 0x58C4BA, a);
            c.blend(X(x), Y(151), X(x + 3), Y(153), 0x58C4BA, a);
        }
        star(dc, X(286), Y(124), int(30 * s), RGB(82, 190, 178));
        star(dc, X(386), Y(126), int(6 * s), white);
        text(dc, gFonts.title, X(396), Y(127), white, "VIDEO ADVANCED");
        star(dc, X(404) + textWidth(dc, gFonts.title, "VIDEO ADVANCED") + int(4 * s), Y(126), int(6 * s), white);

        // Rows: label on the left, value on the right; the selected one in yellow between yellow arrows.
        const int top = 210, step = 50;
        for (int i = 0; i < kRowCount; i++)
        {
            int cy = top + i * step;
            bool on = i == sel;
            text(dc, gFonts.row, X(320), Y(cy), on ? yellow : grey, kRows[i].label);
            text(dc, gFonts.row, X(628), Y(cy), on ? white : grey, valueText(g, i), DT_RIGHT);
            if (on)
            {
                c.blend(X(320), Y(cy + 16), X(628), Y(cy + 19), 0x58C4BA, 0.85f);  // teal bar, like the slider's
                arrow(dc, X(292), Y(cy), int(10 * s), false, yellow, std::max(2, int(3 * s)));
                arrow(dc, X(656), Y(cy), int(10 * s), true, yellow, std::max(2, int(3 * s)));
            }
            else
                for (int x = 320; x < 628; x += 9) c.blend(X(x), Y(cy + 18), X(x + 4), Y(cy + 20), 0x8A8A92, 0.6f);
        }

        // Help for the selected row (and the restart note in yellow), wrapped under the list.
        int hy = top + kRowCount * step + 4;
        SelectObject(dc, gFonts.small);
        SetTextColor(dc, RGB(205, 205, 210));
        std::string help = kRows[sel].help;
        std::wstring wh(help.begin(), help.end());
        RECT hr{ X(320), Y(hy), X(900), Y(hy + 60) };
        DrawTextW(dc, wh.c_str(), int(wh.size()), &hr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        if (needsRestart(g))
            text(dc, gFonts.small, X(320), Y(hy + 62), yellow, "Restart the game to use the new resolution and texture filtering.");

        int px = prompt(dc, c, s, X(256), Y(641), "B", "Done");
        prompt(dc, c, s, px, Y(641), "Y", "Defaults");
    }

    namespace
    {
        // The TUNING page: groups down the left, a row per setting, the value and a bar on the right, and
        // the help and the car's stock value underneath.
        void drawTuning(HDC dc, uint32_t* bits, int width, int height)
        {
            int sel, top;
            {
                std::lock_guard l(gLock);
                sel = gTSel;
                top = gTTop;
            }
            double s = height / 720.0;
            int ox = int((width - 1280 * s) / 2);
            auto X = [&](double v) { return ox + int(v * s); };
            auto Y = [&](double v) { return int(v * s); };
            ensureFonts(height);
            SetBkMode(dc, TRANSPARENT);
            Canvas c{ bits, width, height };
            const COLORREF yellow = RGB(236, 224, 24), white = RGB(240, 240, 240), grey = RGB(178, 178, 184),
                           teal = RGB(88, 196, 186);

            c.blend(0, 0, width, height, 0x000000, 0.35f);
            c.blend(X(150), Y(168), X(212), Y(640), 0x06080A, 0.0f, 0.96f);
            c.blend(X(212), Y(168), X(1010), Y(640), 0x06080A, 0.96f);
            c.blend(X(1010), Y(168), X(1110), Y(640), 0x06080A, 0.96f, 0.0f);
            c.blend(0, Y(646), width, Y(692), 0x000000, 0.97f);

            c.blend(X(300), Y(106), X(980), Y(150), 0x0A0E12, 0.75f, 0.2f);
            for (int x = 300; x < 980; x += 7)
            {
                float a = 0.9f * (1.0f - float(x - 300) / 700.0f);
                c.blend(X(x), Y(104), X(x + 3), Y(106), 0x58C4BA, a);
                c.blend(X(x), Y(151), X(x + 3), Y(153), 0x58C4BA, a);
            }
            star(dc, X(286), Y(124), int(30 * s), RGB(82, 190, 178));
            star(dc, X(386), Y(126), int(6 * s), white);
            text(dc, gFonts.title, X(396), Y(127), white, "TUNING");
            star(dc, X(404) + textWidth(dc, gFonts.title, "TUNING") + int(4 * s), Y(126), int(6 * s), white);

            const int rowTop = 200, step = 40;
            int n = tuning::Count();
            const char* lastGroup = nullptr;
            for (int r = 0; r < kTuneRows && top + r < n; r++)
            {
                int i = top + r;
                const auto& sl = tuning::Get(i);
                int cy = rowTop + r * step;
                bool on = i == sel;
                if (!lastGroup || std::strcmp(lastGroup, sl.group) != 0 || r == 0)
                    text(dc, gFonts.small, X(232), Y(cy), teal, sl.group);
                lastGroup = sl.group;
                text(dc, gFonts.row, X(360), Y(cy), on ? yellow : grey, sl.label);
                text(dc, gFonts.row, X(760), Y(cy), on ? white : grey, tuning::ValueText(i), DT_RIGHT);
                // The bar: where the value sits between the slider's limits, with a tick at stock.
                float v = tuning::Value(i);
                float t = (v - sl.min) / (sl.max - sl.min), d = (sl.def - sl.min) / (sl.max - sl.min);
                c.blend(X(800), Y(cy - 3), X(980), Y(cy + 3), 0x3A3E44, 0.9f);
                c.blend(X(800), Y(cy - 3), X(800 + 180 * t), Y(cy + 3), on ? 0xECE018 : 0x58C4BA, 0.95f);
                c.blend(X(800 + 180 * d) - 1, Y(cy - 8), X(800 + 180 * d) + 1, Y(cy + 8), 0xF0F0F0, 0.8f);
                if (on)
                {
                    c.blend(X(360), Y(cy + 15), X(760), Y(cy + 18), 0x58C4BA, 0.85f);
                    arrow(dc, X(336), Y(cy), int(9 * s), false, yellow, std::max(2, int(3 * s)));
                    arrow(dc, X(786), Y(cy), int(9 * s), true, yellow, std::max(2, int(3 * s)));
                }
            }
            // Scroll marks.
            if (top > 0) text(dc, gFonts.small, X(990), Y(rowTop - 22), grey, "more above", DT_RIGHT);
            if (top + kTuneRows < n) text(dc, gFonts.small, X(990), Y(rowTop + kTuneRows * step - 18), grey, "more below", DT_RIGHT);

            int hy = rowTop + kTuneRows * step + 2;
            SelectObject(dc, gFonts.small);
            SetTextColor(dc, RGB(205, 205, 210));
            std::string help = tuning::Get(sel).help;
            std::wstring wh(help.begin(), help.end());
            RECT hr{ X(360), Y(hy), X(990), Y(hy + 26) };
            DrawTextW(dc, wh.c_str(), int(wh.size()), &hr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            std::string stock = tuning::StockText(sel);
            if (stock.empty()) stock = "Your car's stock values show here after its first race.";
            text(dc, gFonts.small, X(360), Y(hy + 38), teal, stock);
            text(dc, gFonts.small, X(360), Y(hy + 62), yellow, "Changes apply to your car when the next race loads.");

            int px = prompt(dc, c, s, X(256), Y(669), "B", "Done");
            px = prompt(dc, c, s, px, Y(669), "X", "Stock");
            prompt(dc, c, s, px, Y(669), "Y", "All Stock");
        }
    }
#endif
}
