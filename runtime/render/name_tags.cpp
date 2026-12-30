// Names over the other players' cars (see name_tags.h).
//
// Where: the friend's car body position (kernel/netplay.cpp, FriendTag) plus NFSC_TAG_HEIGHT metres (default
// 1.6, world z is up), through the game's camera view matrix (row-vector, guest byte order) at NFSC_TAG_VIEW
// (default 82C6D5E0, one of several copies the game keeps; view space is x right, y down, z forward) and a
// vertical field of view of tan(half) = NFSC_TAG_TANY (default 0.58, about 60 degrees, fitted to the friend car in test screenshots).
#include "name_tags.h"
#include "window.h"
#include "../kernel/guest.h"
#include "../log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace nfsc::netplay
{
    bool FriendTag(float& x, float& y, float& z, std::string& name);
    std::string StatusLine();
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace nfsc::render::nametags
{
    namespace
    {
        std::atomic<uint32_t> gFrameW{ 1280 }, gFrameH{ 720 };

        float be(uint32_t a)
        {
            const uint8_t* p = nfsc::guest::base() + a;
            uint32_t raw = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
            float f;
            std::memcpy(&f, &raw, 4);
            return f;
        }

        // NFSC_TAG_SNAP_AT="t1,t2,...": at those times (seconds after the window opens) copy what the screen
        // shows over the game window, this overlay included, to <NFSC_FRAMES_DIR>/tagsnap_<t>.bmp. The test
        // screenshots are the game's own picture, so they can't show the tags.
        // The tag as last drawn: its picture (premultiplied 0xAARRGGBB, W x H) and where its centre goes in the
        // game picture's own pixels.
        struct LastTag { std::vector<uint32_t> bits; int w = 0, h = 0; float fx = 0, fy = 0; bool on = false; };
        LastTag gLast;

        void snap(int when)
        {
            std::vector<uint32_t> frame;
            uint32_t fw = 0, fh = 0;
            if (!window::CopyFrame(frame, fw, fh) || !fw || !fh) { nfsc::log("tag: no frame to copy"); return; }
            // Blend the tag over the frame (the frame is 0x00RRGGBB).
            if (gLast.on)
                for (int y = 0; y < gLast.h; y++)
                    for (int x = 0; x < gLast.w; x++)
                    {
                        int X = int(gLast.fx) - gLast.w / 2 + x, Y = int(gLast.fy) - gLast.h / 2 + y;
                        if (X < 0 || Y < 0 || X >= int(fw) || Y >= int(fh)) continue;
                        uint32_t t = gLast.bits[size_t(y) * gLast.w + x], a = t >> 24;
                        if (!a) continue;
                        uint32_t& d = frame[size_t(Y) * fw + X];
                        auto ch = [&](int sh) { return ((t >> sh) & 0xFF) + ((d >> sh) & 0xFF) * (255 - a) / 255; };
                        d = (std::min<uint32_t>(ch(16), 255) << 16) | (std::min<uint32_t>(ch(8), 255) << 8) | std::min<uint32_t>(ch(0), 255);
                    }
            const char* dir = std::getenv("NFSC_FRAMES_DIR");
            std::string path = std::string(dir && *dir ? dir : ".") + "\\tagsnap_" + std::to_string(when) + ".bmp";
            if (std::FILE* f = std::fopen(path.c_str(), "wb"))
            {
                BITMAPINFOHEADER ih{};
                ih.biSize = sizeof ih;
                ih.biWidth = LONG(fw);
                ih.biHeight = -LONG(fh);  // top-down
                ih.biPlanes = 1;
                ih.biBitCount = 32;
                ih.biCompression = BI_RGB;
                BITMAPFILEHEADER fhd{};
                fhd.bfType = 0x4D42;
                fhd.bfOffBits = sizeof fhd + sizeof ih;
                fhd.bfSize = fhd.bfOffBits + fw * fh * 4;
                std::fwrite(&fhd, sizeof fhd, 1, f);
                std::fwrite(&ih, sizeof ih, 1, f);
                std::fwrite(frame.data(), 4, frame.size(), f);
                std::fclose(f);
                nfsc::log("tag: game frame with the tag %s saved to %s", gLast.on ? "drawn in" : "(none showing)", path.c_str());
            }
        }

        // One line of text in its own see-through window (the netplay status at the top of the screen).
        struct Label
        {
            static constexpr int W = 960, H = 56;
            HWND wnd = nullptr;
            HDC mem = nullptr;
            uint32_t* bits = nullptr;
            HFONT font = nullptr;
            int fontPx = 0;
            std::string drawn;
            bool shown = false;

            bool create(HWND owner, const wchar_t* cls)
            {
                wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls, L"", WS_POPUP,
                                      0, 0, 1, 1, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
                HDC screen = GetDC(nullptr);
                mem = CreateCompatibleDC(screen);
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof bi.bmiHeader;
                bi.bmiHeader.biWidth = W;
                bi.bmiHeader.biHeight = -H;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
                ReleaseDC(nullptr, screen);
                if (!wnd || !bmp || !bits) return false;
                SelectObject(mem, bmp);
                return true;
            }

            void hide()
            {
                if (shown) { ShowWindow(wnd, SW_HIDE); shown = false; }
            }

            // Draws `text` (white, dark outline, on a faint dark band) centred at screen point (cx, top).
            void show(const std::string& text, int px, int cx, int top)
            {
                if (px != fontPx)
                {
                    if (font) DeleteObject(font);
                    font = CreateFontW(-px, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Bahnschrift");
                    fontPx = px;
                    drawn.clear();
                }
                if (drawn != text)
                {
                    drawn = text;
                    std::wstring w(text.begin(), text.end());
                    static uint8_t outline[W * H];
                    std::memset(bits, 0, size_t(W) * H * 4);
                    SelectObject(mem, font);
                    SetBkMode(mem, TRANSPARENT);
                    SetTextColor(mem, RGB(255, 255, 255));
                    RECT r{ 0, 0, W, H };
                    for (int oy = -2; oy <= 2; oy++)
                        for (int ox = -2; ox <= 2; ox++)
                        {
                            if (!ox && !oy) continue;
                            RECT o{ ox, oy, W + ox, H + oy };
                            DrawTextW(mem, w.c_str(), int(w.size()), &o, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        }
                    GdiFlush();
                    for (int i = 0; i < W * H; i++) outline[i] = uint8_t(bits[i] & 0xFF);
                    std::memset(bits, 0, size_t(W) * H * 4);
                    DrawTextW(mem, w.c_str(), int(w.size()), &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                    GdiFlush();
                    for (int i = 0; i < W * H; i++)
                    {
                        uint32_t t = bits[i] & 0xFF, o = outline[i] * 3 / 4;
                        uint32_t a = std::max(t, o);
                        bits[i] = (a << 24) | (t << 16) | (t << 8) | t;
                    }
                }
                POINT at{ cx - W / 2, top };
                SIZE size{ W, H };
                POINT src{ 0, 0 };
                BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                UpdateLayeredWindow(wnd, nullptr, &at, &size, mem, &src, 0, &blend, ULW_ALPHA);
                if (!shown) { ShowWindow(wnd, SW_SHOWNOACTIVATE); shown = true; }
            }
        };

        void run()
        {
            HWND game = nullptr;
            while (!(game = static_cast<HWND>(window::Handle()))) std::this_thread::sleep_for(std::chrono::milliseconds(200));
            const char* e;
            const uint32_t view = (e = std::getenv("NFSC_TAG_VIEW")) ? uint32_t(std::strtoul(e, nullptr, 16)) : 0x82C6D5E0;
            const float tanY = (e = std::getenv("NFSC_TAG_TANY")) ? float(std::atof(e)) : 0.58f;
            const float lift = (e = std::getenv("NFSC_TAG_HEIGHT")) ? float(std::atof(e)) : 1.6f;

            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"NfscNameTags";
            RegisterClassW(&wc);
            HWND tag = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                       wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, game, nullptr, wc.hInstance, nullptr);
            if (!tag) return;
            Label status;
            bool statusOk = status.create(game, wc.lpszClassName);

            // A small premultiplied-alpha picture for one tag.
            const int W = 480, H = 72;
            HDC screen = GetDC(nullptr);
            HDC mem = CreateCompatibleDC(screen);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = W;
            bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            uint32_t* bits = nullptr;
            HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
            ReleaseDC(nullptr, screen);
            if (!bmp || !bits) return;
            SelectObject(mem, bmp);
            int fontPx = 0;
            HFONT font = nullptr;
            std::string drawn;
            bool shown = false;

            std::vector<int> snaps;
            if (const char* t = std::getenv("NFSC_TAG_SNAP_AT"))
                for (const char* q = t; *q;)
                {
                    char* end;
                    long v = std::strtol(q, &end, 10);
                    if (end == q) break;
                    snaps.push_back(int(v));
                    q = *end == ',' ? end + 1 : end;
                }
            const auto opened = std::chrono::steady_clock::now();
            size_t nextSnap = 0;
            for (;;)
            {
                if (nextSnap < snaps.size() && std::chrono::steady_clock::now() - opened >= std::chrono::seconds(snaps[nextSnap]))
                    snap(snaps[nextSnap++]);
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
                std::this_thread::sleep_for(std::chrono::milliseconds(16));

                // The netplay status line, at the top of the game picture.
                if (statusOk)
                {
                    std::string line = IsIconic(game) ? std::string() : nfsc::netplay::StatusLine();
                    static std::string lastLine;
                    if (line != lastLine) { nfsc::log("status line: \"%s\"", line.c_str()); lastLine = line; }
                    if (line.empty())
                        status.hide();
                    else
                    {
                        RECT c{};
                        POINT o{ 0, 0 };
                        GetClientRect(game, &c);
                        ClientToScreen(game, &o);
                        int ccw = c.right, cch = c.bottom;
                        int ffw = int(gFrameW.load()), ffh = int(gFrameH.load());
                        int ddw = ccw, ddh = ffw ? int(int64_t(ccw) * ffh / ffw) : cch;
                        if (ddh > cch) { ddh = cch; ddw = ffh ? int(int64_t(cch) * ffw / ffh) : ccw; }
                        int px = std::max(14, ddh / 40);
                        status.show(line, std::min(px, 40), o.x + ccw / 2, o.y + (cch - ddh) / 2 + ddh / 24);
                    }
                }

                float wx, wy, wz;
                std::string name;
                bool show = nfsc::netplay::FriendTag(wx, wy, wz, name) && !IsIconic(game);
                RECT rc{};
                POINT origin{ 0, 0 };
                if (show)
                {
                    GetClientRect(game, &rc);
                    ClientToScreen(game, &origin);
                }
                // Where the game's picture is in the window (letterboxed like render/window.cpp).
                int cw = rc.right, ch = rc.bottom;
                int fw = int(gFrameW.load()), fh = int(gFrameH.load());
                int dw = cw, dh = fw ? int(int64_t(cw) * fh / fw) : ch;
                if (dh > ch) { dh = ch; dw = fh ? int(int64_t(ch) * fw / fh) : cw; }
                int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
                float sx = 0, sy = 0, depth = 0;
                if (show && dw > 0 && dh > 0)
                {
                    float px = wx, py = wy, pz = wz + lift;
                    float m[16];
                    for (int i = 0; i < 16; i++) m[i] = be(view + i * 4);
                    float vx = px * m[0] + py * m[4] + pz * m[8] + m[12];
                    float vy = px * m[1] + py * m[5] + pz * m[9] + m[13];
                    float vz = px * m[2] + py * m[6] + pz * m[10] + m[14];
                    depth = vz;
                    float aspect = float(dw) / float(dh);
                    show = vz > 1.0f && vz < 600.0f;
                    if (show)
                    {
                        sx = dx + dw * 0.5f * (1 + vx / (vz * tanY * aspect));
                        sy = dy + dh * 0.5f * (1 + vy / (vz * tanY));
                        show = sx > dx - 50 && sx < dx + dw + 50 && sy > dy - 20 && sy < dy + dh + 20;
                    }
                }
                // NFSC_TAG_LOG=1: every 2 s, where the tag goes, in the game picture's own pixels (to compare
                // with the test screenshots, which don't include this window).
                static const bool logOn = [] { const char* l = std::getenv("NFSC_TAG_LOG"); return l && *l == '1'; }();
                static auto lastLog = std::chrono::steady_clock::now();
                if (logOn && std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(2))
                {
                    lastLog = std::chrono::steady_clock::now();
                    if (dw > 0 && dh > 0 && depth != 0)
                        nfsc::log("tag: \"%s\" %s at (%.0f %.0f) of the %dx%d picture, %.1f m away", name.c_str(), show ? "shown" : "hidden",
                                  (sx - dx) * fw / dw, (sy - dy) * fh / dh, fw, fh, depth);
                    else
                        nfsc::log("tag: none (friend car %s)", depth == 0 ? "not known or behind" : "?");
                }
                if (!show)
                {
                    gLast.on = false;
                    if (shown) { ShowWindow(tag, SW_HIDE); shown = false; }
                    continue;
                }
                // Draw the name (and distance) once per change: white text with a dark outline.
                int px = std::max(14, dh / 36);
                char text[96];
                std::snprintf(text, sizeof text, "%s  %.0f m", name.c_str(), depth);
                if (px != fontPx)
                {
                    if (font) DeleteObject(font);
                    font = CreateFontW(-px, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Bahnschrift");
                    fontPx = px;
                    drawn.clear();
                }
                if (drawn != text)
                {
                    drawn = text;
                    std::wstring w(drawn.begin(), drawn.end());
                    std::memset(bits, 0, size_t(W) * H * 4);
                    SelectObject(mem, font);
                    SetBkMode(mem, TRANSPARENT);
                    // Pass 1: the outline (text drawn around), kept as alpha only.
                    SetTextColor(mem, RGB(255, 255, 255));
                    RECT r{ 0, 0, W, H };
                    static uint8_t outline[480 * 72];
                    for (int oy = -2; oy <= 2; oy++)
                        for (int ox = -2; ox <= 2; ox++)
                        {
                            if (!ox && !oy) continue;
                            RECT o{ r.left + ox, r.top + oy, r.right + ox, r.bottom + oy };
                            DrawTextW(mem, w.c_str(), int(w.size()), &o, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        }
                    GdiFlush();
                    for (int i = 0; i < W * H; i++) outline[i] = uint8_t(bits[i] & 0xFF);
                    std::memset(bits, 0, size_t(W) * H * 4);
                    // Pass 2: the text itself.
                    DrawTextW(mem, w.c_str(), int(w.size()), &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                    GdiFlush();
                    for (int i = 0; i < W * H; i++)
                    {
                        uint32_t t = bits[i] & 0xFF;                   // text coverage
                        uint32_t o = outline[i] * 3 / 4;              // outline coverage (dark)
                        uint32_t a = std::max(t, o);
                        uint32_t c = t;                               // premultiplied white where the text is
                        bits[i] = (a << 24) | (c << 16) | (c << 8) | c;
                    }
                }
                gLast.bits.assign(bits, bits + size_t(W) * H);
                gLast.w = W;
                gLast.h = H;
                gLast.fx = (sx - dx) * fw / dw;
                gLast.fy = (sy - dy) * fh / dh;
                gLast.on = true;
                POINT at{ origin.x + int(sx) - W / 2, origin.y + int(sy) - H / 2 };
                SIZE size{ W, H };
                POINT src{ 0, 0 };
                BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                UpdateLayeredWindow(tag, nullptr, &at, &size, mem, &src, 0, &blend, ULW_ALPHA);
                if (!shown) { ShowWindow(tag, SW_SHOWNOACTIVATE); shown = true; }
            }
        }
    }

    void Start()
    {
        const char* e = std::getenv("NFSC_NAME_TAGS");
        if (e && *e == '0') return;
        std::thread(run).detach();
    }
    void FrameSize(uint32_t width, uint32_t height)
    {
        gFrameW = width;
        gFrameH = height;
    }
}
#else
namespace nfsc::render::nametags
{
    void Start() {}
    void FrameSize(uint32_t, uint32_t) {}
}
#endif
