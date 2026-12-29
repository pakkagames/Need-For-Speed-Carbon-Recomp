#pragma once
#include <cstdint>

// Names over the other players' cars (netplay): a see-through, click-through window over the game window
// draws each friend's name above their car, projected with the game's camera. NFSC_NAME_TAGS=0 turns it off.
namespace nfsc::render::nametags
{
    // Starts the overlay's thread (called once when the game window opens).
    void Start();
    // The size of the game's picture (to place the tags where the letterboxed picture is).
    void FrameSize(uint32_t width, uint32_t height);
}
