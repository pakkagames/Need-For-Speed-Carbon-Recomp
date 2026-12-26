#pragma once
#include <atomic>
#include <cstdint>

// Graphics settings chosen in the in-game VIDEO ADVANCED page (runtime/render/video_menu.cpp), kept in
// nfsc-data/settings.ini. Resolution and texture filtering are read once when the GPU starts, so they take
// effect on the next start; the rest apply at once.
namespace nfsc::settings
{
    struct Graphics
    {
        int resolutionScale = 1;  // 1 = 720p (the console's), 2 = 1440p, 3 = 2160p
        int anisotropic = -1;     // -1 = as the game asks, 0 = off, 1..5 = 1x, 2x, 4x, 8x, 16x
        int fpsCap = 60;          // 30 or 60
        bool fullscreen = false;  // borderless fullscreen on the window's monitor
        bool sharpScaling = false;  // nearest-pixel scaling to the window instead of smooth
        int antiAliasing = 0;       // 0 = off, 1 = FXAA, 2 = FXAA (high)
    };

    // The current settings (loaded on first use). Change them through Set, which saves the file.
    Graphics Get();
    void Set(const Graphics& g);
    // The settings the GPU started with (for "applies on restart" notes).
    Graphics AtStart();
    // Called by the GPU start: remembers AtStart.
    void MarkStarted();
    Graphics Defaults();
}

// Read by Xenia's frame limiter (graphics_system.cc) every vblank: the vblank rate when no movie plays.
extern std::atomic<int> nfsc_fps_cap;
