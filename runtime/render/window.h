#pragma once
#include <cstdint>
#include <string>

namespace nfsc::render::window
{
    // Shows a frame: width x height pixels of 0xAABBGGRR, rows `stride` pixels apart.
    // Opens the window on first use (Windows only; elsewhere nothing is shown).
    void Show(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride);
    // The graphics settings changed (render/settings.h): apply fullscreen and scaling.
    void SettingsChanged();
    // Saves the next painted picture with its overlay as a BMP (only when the overlay draws something).
    void RequestCapture(const std::string& path);
    // The game window (HWND on Windows; null before it opens).
    void* Handle();
}
