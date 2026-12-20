#pragma once
// The software reference renderer: draws the game's GPU commands on the CPU.
//
// Called from the command processor (runtime/kernel/gpu.cpp) as it walks the packet stream:
//   LoadShader for IM_LOAD / IM_LOAD_IMMEDIATE, Draw for DRAW_INDX / DRAW_INDX_2, Present for VdSwap.
// It reads the GPU state (registers, shader constants, fetch constants) through gpu::Register.
#include <cstdint>

namespace nfsc::render
{
    // Whether drawing is on (NFSC_RENDER, default on). With it off, draws are only counted.
    bool Enabled();
    bool Capturing();  // true while NFSC_CAPTURE_AT is recording a frame

    // type: 0 vertex, 1 pixel. microcode: guest address of big-endian dwords.
    void LoadShader(uint32_t type, uint32_t microcodeAddress, uint32_t dwords);

    // A draw: the VGT_DRAW_INITIATOR value, and where its indices are. For DMA indices, indexAddress is
    // a guest physical address and indexInfo its size word; for immediate indices, indexAddress is the
    // guest address of the indices in the packet.
    void Draw(uint32_t initiator, uint32_t indexAddress, uint32_t indexInfo, bool immediate);

    // Shows the front buffer that VdSwap names (a guest physical address).
    void Present(uint32_t frontBufferAddress, uint32_t width, uint32_t height);

    // With the Direct3D 12 renderer: every 2 seconds, saves the front buffer (8_8_8_8, tiled, at a
    // physical address; Xenia copies resolves back to guest memory) as nfsc-data/frames/latest.bmp.
    void SaveGuestFrontBuffer(uint32_t physicalAddress, uint32_t width, uint32_t height, uint32_t format);
    // A host frame (the D3D12 renderer's output), rows of 32-bit pixels in a DXGI format.
    void ShowHostFrame(const void* data, uint32_t width, uint32_t height, uint32_t pitchBytes, uint32_t dxgiFormat);
}
