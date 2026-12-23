#pragma once
#include <cstdint>

namespace nfsc::audio
{
    // One frame the game submitted to the audio driver: 256 samples x 6 channels, big-endian floats,
    // channel-major, in guest memory (host pointer).
    void SubmitFrame(const uint8_t* guestSamples);
    // Logs underrun/drop counts (with the status report).
    void Report();
}
