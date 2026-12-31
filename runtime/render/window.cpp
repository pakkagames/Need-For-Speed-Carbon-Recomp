#include "window.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "settings.h"
#include "video_menu.h"
#include "name_tags.h"
#include "xenia/nfsc_stats.h"

namespace nfsc::gpu::d3d12 { bool Requested(); }  // kernel/gpu.h

namespace nfsc::render::window
{
    namespace
    {
        constexpr UINT kApplySettings = WM_APP + 1, kOverlayChanged = WM_APP + 2;
        // Direct presentation (Xenia presents the GPU's frame through a DXGI swap chain on this child
        // window, kept at the picture's 16:9 inside the main window). Hidden while the VIDEO ADVANCED
        // page or its prompt is drawn: those frames come the read-back way and are painted with GDI.
        // NFSC_DIRECT_PRESENT=0 always uses the read-back way.
        HWND gPresentChild = nullptr;
        std::atomic<bool> gChildShown{ false };

        std::mutex gLock;
        // Frames are 0x00RRGGBB, as GDI wants. Show converts into gBack (its own), then swaps it with
        // gFrame under the lock; the paint swaps gFrame into gPaint and draws that without the lock.
        std::vector<uint32_t> gBack, gFrame, gPaint;
        uint32_t gBackW = 0, gBackH = 0, gWidth = 0, gHeight = 0, gPaintW = 0, gPaintH = 0;
        bool gNewFrame = false;
        HWND gWindow = nullptr;
        bool gFullscreen = false;
        RECT gWindowedRect{};

        // A DIB section the overlay (the VIDEO ADVANCED page) is drawn on, at the frame's size.
        HDC gOverlayDc = nullptr;
        HBITMAP gOverlayBitmap = nullptr;
        uint32_t* gOverlayBits = nullptr;
        uint32_t gOverlayW = 0, gOverlayH = 0;
        std::string gCapturePath;  // RequestCapture

        void saveBmp(const std::string& path, const uint32_t* bits, uint32_t w, uint32_t h)
        {
            BITMAPFILEHEADER fh{};
            BITMAPINFOHEADER ih{};
            ih.biSize = sizeof ih; ih.biWidth = LONG(w); ih.biHeight = -LONG(h); ih.biPlanes = 1; ih.biBitCount = 32;
            ih.biCompression = BI_RGB;
            fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + w * h * 4;
            if (FILE* f = std::fopen(path.c_str(), "wb"))
            {
                std::fwrite(&fh, sizeof fh, 1, f);
                std::fwrite(&ih, sizeof ih, 1, f);
                std::fwrite(bits, 4, size_t(w) * h, f);
                std::fclose(f);
            }
        }

        void ensureOverlay(HDC screen, uint32_t w, uint32_t h)
        {
            if (gOverlayDc && gOverlayW == w && gOverlayH == h) return;
            if (!gOverlayDc) gOverlayDc = CreateCompatibleDC(screen);
            if (gOverlayBitmap) DeleteObject(gOverlayBitmap);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = LONG(w);
            bi.bmiHeader.biHeight = -LONG(h);
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            gOverlayBitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            gOverlayBits = static_cast<uint32_t*>(bits);
            SelectObject(gOverlayDc, gOverlayBitmap);
            gOverlayW = w; gOverlayH = h;
        }

        RECT letterbox(HWND hwnd, uint32_t w, uint32_t h)
        {
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (!w || !h) { w = 1280; h = 720; }
            int cw = rc.right, ch = rc.bottom;
            int dw = cw, dh = int(int64_t(cw) * h / w);
            if (dh > ch) { dh = ch; dw = int(int64_t(ch) * w / h); }
            int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
            return RECT{ dx, dy, dx + dw, dy + dh };
        }

        void placeChild(HWND parent)
        {
            if (!gPresentChild) return;
            RECT r = letterbox(parent, 16, 9);
            SetWindowPos(gPresentChild, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }

        // Ends the game at once. TerminateProcess, not ExitProcess: the game's threads hold locks that the
        // normal exit path (static destructors, DLL shutdown) can wait on forever, leaving it running unseen.
        [[noreturn]] void quit(const char* why)
        {
            std::fprintf(stderr, "[nfsc] %s: quitting\n", why);
            std::fflush(stderr);
            TerminateProcess(GetCurrentProcess(), 0);
            for (;;) Sleep(1000);
        }

        LRESULT CALLBACK childProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            if (msg == WM_ERASEBKGND) return 1;
            if (msg == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); return 0; }
            // Clicks and keys belong to the main window.
            if (msg == WM_NCHITTEST) return HTTRANSPARENT;
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        // Borderless fullscreen on the window's monitor, or back to the window it had.
        void applyDisplay(HWND hwnd)
        {
            bool want = settings::Get().fullscreen;
            if (want == gFullscreen) { InvalidateRect(hwnd, nullptr, FALSE); return; }
            if (want)
            {
                GetWindowRect(hwnd, &gWindowedRect);
                MONITORINFO mi{ sizeof(mi) };
                GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
                SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
                SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                             mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            }
            else
            {
                SetWindowLongW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
                SetWindowPos(hwnd, HWND_NOTOPMOST, gWindowedRect.left, gWindowedRect.top,
                             gWindowedRect.right - gWindowedRect.left, gWindowedRect.bottom - gWindowedRect.top,
                             SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            }
            gFullscreen = want;
            InvalidateRect(hwnd, nullptr, TRUE);
        }

        LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            // Closing the game window quits the game (nothing else would end the process).
            if (msg == WM_CLOSE || msg == WM_DESTROY || msg == WM_ENDSESSION ||
                (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_CLOSE))
                quit("window closed");
            if (msg == WM_PAINT)
            {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc;
                GetClientRect(hwnd, &rc);
                std::string capture;
                {
                    std::lock_guard lock(gLock);
                    if (gNewFrame)
                    {
                        std::swap(gFrame, gPaint);
                        gPaintW = gWidth; gPaintH = gHeight;
                        gNewFrame = false;
                    }
                    std::swap(capture, gCapturePath);
                }
                const uint32_t gWidth = gPaintW, gHeight = gPaintH;
                const std::vector<uint32_t>& gFrame = gPaint;
                if (gWidth && gHeight && gFrame.size() >= size_t(gWidth) * gHeight)
                {
                    // Keep the picture's shape: black bars where the window's shape differs.
                    int cw = rc.right, ch = rc.bottom;
                    int dw = cw, dh = int(int64_t(cw) * gHeight / gWidth);
                    if (dh > ch) { dh = ch; dw = int(int64_t(ch) * gWidth / gHeight); }
                    int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
                    HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                    if (dy > 0) { RECT a{ 0, 0, cw, dy }, b{ 0, dy + dh, cw, ch }; FillRect(dc, &a, black); FillRect(dc, &b, black); }
                    if (dx > 0) { RECT a{ 0, 0, dx, ch }, b{ dx + dw, 0, cw, ch }; FillRect(dc, &a, black); FillRect(dc, &b, black); }
                    SetStretchBltMode(dc, settings::Get().sharpScaling ? COLORONCOLOR : HALFTONE);
                    SetBrushOrgEx(dc, 0, 0, nullptr);
                    if (gChildShown) {}  // the swap chain shows the picture
                    else if (videomenu::WantsDraw())
                    {
                        ensureOverlay(dc, gWidth, gHeight);
                        std::memcpy(gOverlayBits, gFrame.data(), gFrame.size() * 4);
                        videomenu::Draw(gOverlayDc, gOverlayBits, int(gWidth), int(gHeight));
                        GdiFlush();
                        if (!capture.empty()) saveBmp(capture, gOverlayBits, gWidth, gHeight);
                        StretchBlt(dc, dx, dy, dw, dh, gOverlayDc, 0, 0, int(gWidth), int(gHeight), SRCCOPY);
                    }
                    else
                    {
                        BITMAPINFO bi{};
                        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
                        bi.bmiHeader.biWidth = LONG(gWidth);
                        bi.bmiHeader.biHeight = -LONG(gHeight);  // top-down
                        bi.bmiHeader.biPlanes = 1;
                        bi.bmiHeader.biBitCount = 32;
                        bi.bmiHeader.biCompression = BI_RGB;
                        StretchDIBits(dc, dx, dy, dw, dh, 0, 0, int(gWidth), int(gHeight), gFrame.data(), &bi,
                                      DIB_RGB_COLORS, SRCCOPY);
                    }
                }
                EndPaint(hwnd, &ps);
                return 0;
            }
            if (msg == WM_ERASEBKGND) return 1;
            if (msg == kApplySettings) { applyDisplay(hwnd); return 0; }
            if (msg == WM_SIZE) { placeChild(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
            if (msg == kOverlayChanged)
            {
                bool show = wp != 0;
                if (gPresentChild) ShowWindow(gPresentChild, show ? SW_SHOWNA : SW_HIDE);
                gChildShown = show && gPresentChild;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            // Alt + Enter: fullscreen on/off (saved like the menu's Display Mode).
            if (msg == WM_SYSKEYDOWN && wp == VK_RETURN && (HIWORD(lp) & KF_ALTDOWN) && !(HIWORD(lp) & KF_REPEAT))
            {
                settings::Graphics g = settings::Get();
                g.fullscreen = !g.fullscreen;
                settings::Set(g);
                applyDisplay(hwnd);
                return 0;
            }
            if (msg == WM_SYSCHAR && wp == VK_RETURN) return 0;  // no beep
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        void thread()
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"NfscRecomp";
            wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
            RegisterClassW(&wc);
            RECT r{ 0, 0, 1280, 720 };
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            gWindow = CreateWindowW(wc.lpszClassName, nfsc::gpu::d3d12::Requested() ? L"Need for Speed Carbon (recompiled) - Direct3D 12" : L"Need for Speed Carbon (recompiled) - software renderer",
                                    WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                                    r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
            const char* direct = std::getenv("NFSC_DIRECT_PRESENT");
            if (nfsc::gpu::d3d12::Requested() && !(direct && direct[0] == '0'))
            {
                WNDCLASSW cc{};
                cc.lpfnWndProc = childProc;
                cc.hInstance = wc.hInstance;
                cc.lpszClassName = L"NfscRecompPresent";
                cc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                RegisterClassW(&cc);
                gPresentChild = CreateWindowExW(WS_EX_NOPARENTNOTIFY, cc.lpszClassName, L"", WS_CHILD | WS_CLIPSIBLINGS,
                                                0, 0, 16, 9, gWindow, nullptr, wc.hInstance, nullptr);
                placeChild(gWindow);
                xe::nfsc_stats::present_hwnd = gPresentChild;
            }
            applyDisplay(gWindow);  // fullscreen from the settings file
            // If the window goes away by any other route, quit too.
            std::thread([] {
                for (;;)
                {
                    Sleep(500);
                    if (gWindow && !IsWindow(gWindow)) quit("window gone");
                }
            }).detach();
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            quit("window message loop ended");
        }
    }

    void* Handle() { return gWindow; }

    namespace
    {
        std::mutex gCopyLock;
        std::atomic<bool> gWantCopy{ false };
        bool gCopyReady = false;
        std::vector<uint32_t> gCopy;
        uint32_t gCopyW = 0, gCopyH = 0;
    }
    bool CopyFrame(std::vector<uint32_t>& out, uint32_t& width, uint32_t& height)
    {
        {
            std::lock_guard l(gCopyLock);
            gCopyReady = false;
        }
        gWantCopy = true;
        for (int i = 0; i < 100; i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            std::lock_guard l(gCopyLock);
            if (gCopyReady)
            {
                out = gCopy;
                width = gCopyW;
                height = gCopyH;
                return true;
            }
        }
        gWantCopy = false;
        return false;
    }

    void Show(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride)
    {
        static std::once_flag started;
        std::call_once(started, [] { std::thread(thread).detach(); nametags::Start(); });
        nametags::FrameSize(width, height);
        videomenu::DetectVideoPage(rgba, width, height, stride);
        if (gPresentChild)
        {
            // Show the swap chain's window while Xenia is presenting and the menu draws nothing.
            static uint64_t lastPresented = 0;
            static auto lastProgress = std::chrono::steady_clock::now();
            uint64_t presented = xe::nfsc_stats::presented_frames.load();
            auto now = std::chrono::steady_clock::now();
            if (presented != lastPresented) { lastPresented = presented; lastProgress = now; }
            bool menu = videomenu::WantsDraw();
            xe::nfsc_stats::present_suspended = menu;
            bool presenting = !menu && now - lastProgress < std::chrono::milliseconds(500) && presented > 0;
            if (presenting != gChildShown.load()) PostMessageW(gWindow, kOverlayChanged, presenting ? 1 : 0, 0);
        }
        gBack.resize(size_t(width) * height);
        for (uint32_t y = 0; y < height; y++)
        {
            const uint32_t* src = rgba + size_t(y) * stride;
            uint32_t* dst = gBack.data() + size_t(y) * width;
            for (uint32_t x = 0; x < width; x++)
            {
                uint32_t p = src[x];
                dst[x] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        }
        if (gWantCopy.exchange(false))
        {
            std::lock_guard l(gCopyLock);
            gCopy = gBack;
            gCopyW = width;
            gCopyH = height;
            gCopyReady = true;
        }
        {
            std::lock_guard lock(gLock);
            std::swap(gBack, gFrame);
            gWidth = width; gHeight = height;
            gNewFrame = true;
        }
        // While one of our pages is open (drawn in software over the frame, which is slow at high resolutions),
        // repaint only when the page changed or every 250 ms, not for every game frame.
        bool repaint = true;
        if (videomenu::Visible())
        {
            static uint32_t lastVersion = ~0u;
            static auto lastPaint = std::chrono::steady_clock::time_point{};
            auto t = std::chrono::steady_clock::now();
            uint32_t v = videomenu::Version();
            repaint = v != lastVersion || t - lastPaint > std::chrono::milliseconds(250);
            if (repaint) { lastVersion = v; lastPaint = t; }
        }
        if (gWindow && repaint) InvalidateRect(gWindow, nullptr, FALSE);
    }

    void RequestCapture(const std::string& path)
    {
        std::lock_guard lock(gLock);
        gCapturePath = path;
    }

    void SettingsChanged()
    {
        if (gWindow) PostMessageW(gWindow, kApplySettings, 0, 0);
    }
}
#else
namespace nfsc::render::window
{
    void Show(const uint32_t*, uint32_t, uint32_t, uint32_t) {}
    void SettingsChanged() {}
    void RequestCapture(const std::string&) {}
}
#endif
