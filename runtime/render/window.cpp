#include "window.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace nfsc::gpu::d3d12 { bool Requested(); }  // kernel/gpu.h

namespace nfsc::render::window
{
    namespace
    {
        std::mutex gLock;
        std::vector<uint32_t> gFrame;  // 0x00RRGGBB, as GDI wants
        uint32_t gWidth = 0, gHeight = 0;
        HWND gWindow = nullptr;

        LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            if (msg == WM_PAINT)
            {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc;
                GetClientRect(hwnd, &rc);
                std::lock_guard lock(gLock);
                if (gWidth && gHeight)
                {
                    BITMAPINFO bi{};
                    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
                    bi.bmiHeader.biWidth = LONG(gWidth);
                    bi.bmiHeader.biHeight = -LONG(gHeight);  // top-down
                    bi.bmiHeader.biPlanes = 1;
                    bi.bmiHeader.biBitCount = 32;
                    bi.bmiHeader.biCompression = BI_RGB;
                    SetStretchBltMode(dc, HALFTONE);
                    StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, int(gWidth), int(gHeight), gFrame.data(), &bi,
                                  DIB_RGB_COLORS, SRCCOPY);
                }
                EndPaint(hwnd, &ps);
                return 0;
            }
            if (msg == WM_ERASEBKGND) return 1;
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
                                    WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                                    r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    void Show(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride)
    {
        static std::once_flag started;
        std::call_once(started, [] { std::thread(thread).detach(); });
        {
            std::lock_guard lock(gLock);
            gWidth = width; gHeight = height;
            gFrame.resize(size_t(width) * height);
            for (uint32_t y = 0; y < height; y++)
                for (uint32_t x = 0; x < width; x++)
                {
                    uint32_t p = rgba[size_t(y) * stride + x];
                    gFrame[size_t(y) * width + x] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
                }
        }
        if (gWindow) InvalidateRect(gWindow, nullptr, FALSE);
    }
}
#else
namespace nfsc::render::window
{
    void Show(const uint32_t*, uint32_t, uint32_t, uint32_t) {}
}
#endif
