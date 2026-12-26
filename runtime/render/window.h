#pragma once
#include <cstdint>

namespace nfsc::render::window
{
    // Shows a frame: width x height pixels of 0xAABBGGRR, rows `stride` pixels apart.
    // Opens the window on first use (Windows only; elsewhere nothing is shown).
    void Show(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride);
    // The graphics settings changed (render/settings.h): apply fullscreen and scaling.
    void SettingsChanged();
}
