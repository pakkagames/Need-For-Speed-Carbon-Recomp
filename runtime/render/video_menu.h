#pragma once
#include <cstdint>
#include <string>

// The *VIDEO ADVANCED* page: graphics settings drawn over the game in the style of its own option pages
// (EA TRAX and friends), opened with X (or F10) on the game's Options > Video page. Also the TUNING page
// (F9, or Back + X on a controller): the player's car setup from kernel/tuning.h.
namespace nfsc::videomenu
{
    // Called by the pad reader (kernel/xam_imports.cpp) with the buttons (XINPUT bits) and left stick
    // of each poll. Returns true if the page is open: the game must then see no input at all.
    bool FilterPad(uint16_t& buttons, int16_t lx, int16_t ly, bool f10Down, bool f9Down = false);

    bool Visible();
    // The one-line prompt to show over the game's own page ("Y Tuning" on Performance, "X Advanced" on
    // Video), at (x720, y720) in 1280x720 units; drawn by render/name_tags.cpp. False when none.
    bool PromptWanted(char& letter, std::string& action, float& x720, float& y720);
    // Changes whenever the open page should be drawn again.
    uint32_t Version();
    // Whether the game's own Options > Video page is on screen (then the "Advanced" prompt shows).
    void SetOnVideoPage(bool on);
    // Looks for the game's Video page title in a displayed frame (0xAABBGGRR) and sets OnVideoPage.
    void DetectVideoPage(const uint32_t* rgba, uint32_t width, uint32_t height, uint32_t stride);
    bool OnVideoPage();
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
namespace nfsc::videomenu
{
    // Draws the page (or the prompt) onto a frame: dc is a memory DC with `bits` (0x00RRGGBB, top-down,
    // width x height) selected. Called from the window's paint (render/window.cpp).
    void Draw(HDC dc, uint32_t* bits, int width, int height);
    // Whether Draw has anything to draw this frame.
    bool WantsDraw();
}
#endif
