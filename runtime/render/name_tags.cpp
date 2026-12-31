// Names over the other players' cars (see name_tags.h).
//
// Where: the friend's car body position (kernel/netplay.cpp, FriendTag) plus NFSC_TAG_HEIGHT metres (default
// 1.6, world z is up), through the game's camera view matrix (row-vector, guest byte order) at NFSC_TAG_VIEW
// (default 82C6D5E0, one of several copies the game keeps; view space is x right, y down, z forward) and a
// vertical field of view of tan(half) = NFSC_TAG_TANY (default 0.58, about 60 degrees, fitted to the friend car in test screenshots).
#include "name_tags.h"
#include "video_menu.h"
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
    struct Tag { float x, y, z; std::string name; };
    void FriendTags(std::vector<Tag>& out);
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
        std::vector<LastTag> gLast;  // one per tag window (written and read on the overlay thread)

        void snap(int when)
        {
            std::vector<uint32_t> frame;
            uint32_t fw = 0, fh = 0;
            if (!window::CopyFrame(frame, fw, fh) || !fw || !fh) { nfsc::log("tag: no frame to copy"); return; }
            // Blend the tags over the frame (the frame is 0x00RRGGBB).
            int drawnTags = 0;
            for (auto& t0 : gLast)
            {
                if (!t0.on) continue;
                drawnTags++;
                for (int y = 0; y < t0.h; y++)
                    for (int x = 0; x < t0.w; x++)
                    {
                        int X = int(t0.fx) - t0.w / 2 + x, Y = int(t0.fy) - t0.h / 2 + y;
                        if (X < 0 || Y < 0 || X >= int(fw) || Y >= int(fh)) continue;
                        uint32_t t = t0.bits[size_t(y) * t0.w + x], a = t >> 24;
                        if (!a) continue;
                        uint32_t& d = frame[size_t(Y) * fw + X];
                        auto ch = [&](int sh) { return ((t >> sh) & 0xFF) + ((d >> sh) & 0xFF) * (255 - a) / 255; };
                        d = (std::min<uint32_t>(ch(16), 255) << 16) | (std::min<uint32_t>(ch(8), 255) << 8) | std::min<uint32_t>(ch(0), 255);
                    }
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
                nfsc::log("tag: game frame with %d tag(s) drawn in saved to %s", drawnTags, path.c_str());
            }
        }

        // One line of text in its own see-through window (the netplay status at the top of the screen).
        struct Label
        {
            int W = 960, H = 56;
            std::vector<uint8_t> outline;
            HWND wnd = nullptr;
            HDC mem = nullptr;
            uint32_t* bits = nullptr;
            HFONT font = nullptr;
            int fontPx = 0;
            std::string drawn;
            bool shown = false;
            int left = 0, topY = 0;  // where it was last put on screen

            bool create(HWND owner, const wchar_t* cls, int w = 960, int h = 56)
            {
                W = w;
                H = h;
                outline.assign(size_t(W) * H, 0);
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

            // A button prompt drawn exactly like the old in-frame one on the Video page (X Advanced): a thick
            // white ring with a dark edge and a dark disc inside, a bold white letter, then the action in light
            // grey with a hard dark shadow; the ring's centre at screen point (cx, cy). s = picture height / 720.
            void showPrompt(char letter, const std::string& action, double s, int cx, int cy)
            {
                std::string key = std::string(1, letter) + action + std::to_string(int(s * 100));
                const float ro = float(16.0 * s), ri = float(12.5 * s), edge = float(1.6 * s);
                const int pad = int(ro + edge) + 4;
                const int ccx = pad, ccy = H / 2;
                if (drawn != key)
                {
                    drawn = key;
                    HFONT glyph = CreateFontW(-std::max(10, int(19 * s)), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Bahnschrift");
                    HFONT label = CreateFontW(-std::max(10, int(20 * s)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                              L"Bahnschrift SemiCondensed");
                    std::wstring a(action.begin(), action.end()), l(1, wchar_t(letter));
                    const int tx = ccx + int(ro + 7 * s), sh = std::max(1, int(1.5 * s));
                    SetBkMode(mem, TRANSPARENT);
                    SetTextColor(mem, RGB(255, 255, 255));
                    // Coverage masks, drawn white on black: the letter, the action's shadow, the action.
                    auto mask = [&](HFONT f, const std::wstring& str, RECT r, UINT fmt, std::vector<uint8_t>& out) {
                        std::memset(bits, 0, size_t(W) * H * 4);
                        SelectObject(mem, f);
                        DrawTextW(mem, str.c_str(), int(str.size()), &r, fmt | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        GdiFlush();
                        out.resize(size_t(W) * H);
                        for (int i = 0; i < W * H; i++) out[size_t(i)] = uint8_t(bits[i] & 0xFF);
                    };
                    std::vector<uint8_t> letterCov, shadowCov, textCov;
                    mask(glyph, l, RECT{ ccx - 200, ccy - 200, ccx + 200, ccy + 200 }, DT_CENTER, letterCov);
                    mask(label, a, RECT{ tx + sh, sh - 200 + ccy, W, ccy + 200 + sh }, DT_LEFT, shadowCov);
                    mask(label, a, RECT{ tx, ccy - 200, W, ccy + 200 }, DT_LEFT, textCov);
                    auto cover = [](float v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : v; };
                    for (int y = 0; y < H; y++)
                        for (int x = 0; x < W; x++)
                        {
                            size_t i = size_t(y) * W + x;
                            float C[3] = { 0, 0, 0 }, A = 0;  // premultiplied
                            auto over = [&](float r, float g, float b, float al) {
                                if (al <= 0) return;
                                C[0] = r * al + C[0] * (1 - al);
                                C[1] = g * al + C[1] * (1 - al);
                                C[2] = b * al + C[2] * (1 - al);
                                A = al + A * (1 - al);
                            };
                            float d = std::sqrt(float((x - ccx) * (x - ccx) + (y - ccy) * (y - ccy)));
                            over(8, 9, 12, 0.75f * cover(ro + edge - d + 0.5f) * cover(d - (ro - 0.5f) + 0.5f));
                            over(20, 22, 27, 0.85f * cover(ri - d + 0.5f));
                            over(244, 244, 244, cover(ro - d + 0.5f) * cover(d - ri + 0.5f));
                            over(246, 246, 246, letterCov[i] / 255.0f);
                            over(8, 8, 10, shadowCov[i] / 255.0f);
                            over(186, 186, 190, textCov[i] / 255.0f);
                            bits[i] = (uint32_t(A * 255 + 0.5f) << 24) | (uint32_t(C[0] + 0.5f) << 16) | (uint32_t(C[1] + 0.5f) << 8) |
                                      uint32_t(C[2] + 0.5f);
                        }
                    DeleteObject(glyph);
                    DeleteObject(label);
                }
                left = cx - ccx;
                topY = cy - H / 2;
                POINT at{ left, topY };
                SIZE size{ W, H };
                POINT src{ 0, 0 };
                BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                UpdateLayeredWindow(wnd, nullptr, &at, &size, mem, &src, 0, &blend, ULW_ALPHA);
                if (!shown) { ShowWindow(wnd, SW_SHOWNOACTIVATE); shown = true; }
            }

            void hide()
            {
                if (shown) { ShowWindow(wnd, SW_HIDE); shown = false; }
            }

            // Draws `text` (white with a dark outline) centred on screen point (cx, top + H / 2).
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
                left = cx - W / 2;
                topY = top;
                POINT at{ left, top };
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
            Label status;
            bool statusOk = status.create(game, wc.lpszClassName);
            Label promptLabel;
            bool promptOk = promptLabel.create(game, wc.lpszClassName, 760, 140);
            constexpr int kTags = 7, TW = 480, TH = 72;
            Label tags[kTags];
            int tagCount = 0;
            for (; tagCount < kTags && tags[tagCount].create(game, wc.lpszClassName, TW, TH); tagCount++) {}
            gLast.assign(size_t(tagCount), LastTag{});
            if (!statusOk && !tagCount) return;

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
            static const bool logOn = [] { const char* l = std::getenv("NFSC_TAG_LOG"); return l && *l == '1'; }();
            const auto opened = std::chrono::steady_clock::now();
            auto lastLog = opened;
            size_t nextSnap = 0;
            std::vector<nfsc::netplay::Tag> friends;
            for (;;)
            {
                if (nextSnap < snaps.size() && std::chrono::steady_clock::now() - opened >= std::chrono::seconds(snaps[nextSnap]))
                    snap(snaps[nextSnap++]);
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
                std::this_thread::sleep_for(std::chrono::milliseconds(16));

                // Where the game's picture is on screen (letterboxed like render/window.cpp).
                bool visible = !IsIconic(game);
                RECT rc{};
                POINT origin{ 0, 0 };
                GetClientRect(game, &rc);
                ClientToScreen(game, &origin);
                int cw = rc.right, ch = rc.bottom;
                int fw = int(gFrameW.load()), fh = int(gFrameH.load());
                int dw = cw, dh = fw ? int(int64_t(cw) * fh / fw) : ch;
                if (dh > ch) { dh = ch; dw = fh ? int(int64_t(ch) * fw / fh) : cw; }
                int dx = (cw - dw) / 2, dy = (ch - dh) / 2;

                // The netplay status line, at the top of the game picture.
                if (statusOk)
                {
                    std::string line = visible ? nfsc::netplay::StatusLine() : std::string();
                    static std::string lastLine;
                    if (line != lastLine) { nfsc::log("status line: \"%s\"", line.c_str()); lastLine = line; }
                    if (line.empty() || dh <= 0)
                        status.hide();
                    else
                        status.show(line, std::min(std::max(14, dh / 40), 40), origin.x + cw / 2, origin.y + dy + dh / 24);
                }

                // The "Y Tuning" / "X Advanced" prompt over the game's own Performance / Video page.
                if (promptOk)
                {
                    char letter = 0;
                    std::string action;
                    float x720 = 0, y720 = 0;
                    if (visible && dh > 0 && nfsc::videomenu::PromptWanted(letter, action, x720, y720))
                    {
                        double ps = dh / 720.0;
                        int ox = dx + int((dw - 1280 * ps) / 2);
                        promptLabel.showPrompt(letter, action, ps, origin.x + ox + int(x720 * ps), origin.y + dy + int(y720 * ps));
                    }
                    else
                        promptLabel.hide();
                }

                // A name tag over each friend's car: "<name>  <distance> m", 1.6 m above the car.
                friends.clear();
                if (visible && dw > 0 && dh > 0) nfsc::netplay::FriendTags(friends);
                float m[16];
                if (!friends.empty())
                    for (int i = 0; i < 16; i++) m[i] = be(view + i * 4);
                bool logNow = logOn && std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(2);
                if (logNow) lastLog = std::chrono::steady_clock::now();
                int used = 0;
                for (auto& f : friends)
                {
                    if (used >= tagCount) break;
                    float px = f.x, py = f.y, pz = f.z + lift;
                    float vx = px * m[0] + py * m[4] + pz * m[8] + m[12];
                    float vy = px * m[1] + py * m[5] + pz * m[9] + m[13];
                    float vz = px * m[2] + py * m[6] + pz * m[10] + m[14];
                    if (!(vz > 1.0f && vz < 600.0f)) { if (logNow) nfsc::log("tag: \"%s\" behind or too far (%.0f m)", f.name.c_str(), vz); continue; }
                    float aspect = float(dw) / float(dh);
                    float sx = dx + dw * 0.5f * (1 + vx / (vz * tanY * aspect));
                    float sy = dy + dh * 0.5f * (1 + vy / (vz * tanY));
                    if (!(sx > dx - 50 && sx < dx + dw + 50 && sy > dy - 20 && sy < dy + dh + 20)) continue;
                    if (logNow)
                        nfsc::log("tag: \"%s\" at (%.0f %.0f) of the %dx%d picture, %.1f m away", f.name.c_str(),
                                  (sx - dx) * fw / dw, (sy - dy) * fh / dh, fw, fh, vz);
                    char text[96];
                    std::snprintf(text, sizeof text, "%s  %.0f m", f.name.c_str(), vz);
                    Label& t = tags[used];
                    t.show(text, std::max(14, dh / 36), origin.x + int(sx), origin.y + int(sy) - TH / 2);
                    LastTag& last = gLast[size_t(used)];
                    last.bits.assign(t.bits, t.bits + size_t(TW) * TH);
                    last.w = TW;
                    last.h = TH;
                    last.fx = (sx - dx) * fw / dw;
                    last.fy = (sy - dy) * fh / dh;
                    last.on = true;
                    used++;
                }
                for (int i = used; i < tagCount; i++)
                {
                    tags[i].hide();
                    gLast[size_t(i)].on = false;
                }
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
