#pragma once
// Runs a parsed Xenos shader program for one vertex or one pixel.
#include "program.h"

namespace nfsc::render
{
    // Not zero-initialised (the per-pixel shader state is large); code that needs zeros says so.
    struct Float4
    {
        float v[4];
        float& operator[](int i) { return v[i]; }
        float operator[](int i) const { return v[i]; }
    };

    // What a shader reads from the outside: constants and memory.
    class Environment
    {
    public:
        virtual ~Environment() = default;
        const float* constants = nullptr;        // this stage's 256 float4 constants (c0..c255)
        const uint32_t* boolConstants = nullptr;  // 256 bits
        const uint32_t* loopConstants = nullptr;  // 32 dwords: count | start << 8 | step << 16
        virtual Float4 VertexFetch(const xe::gpu::ParsedVertexFetchInstruction& op, uint32_t fetchConstant, float index) = 0;
        virtual Float4 TextureFetch(const xe::gpu::ParsedTextureFetchInstruction& op, uint32_t fetchConstant,
                                    const Float4& coordinates) = 0;
    };

    struct ShaderState
    {
        // Only what a shader may read before writing is cleared: the outputs and the flags.
        ShaderState()
        {
            for (auto& c : colors) c = Float4{ { 0, 0, 0, 0 } };
            position = Float4{ { 0, 0, 0, 1 } };
            pointSizeEdgeKill = Float4{ { 0, 0, 0, 0 } };
            for (auto& i : interpolators) i = Float4{ { 0, 0, 0, 0 } };
        }
        void ClearRegisters(uint32_t count) { for (uint32_t i = 0; i < count && i < 64; i++) r[i] = Float4{ { 0, 0, 0, 0 } }; }
        Float4 r[64];             // temporaries; a vertex shader starts with the vertex index in r0.x,
                                  // a pixel shader with its interpolators in r0..
        Float4 interpolators[16];  // vertex shader exports
        Float4 position;
        Float4 pointSizeEdgeKill;
        Float4 colors[4];          // pixel shader exports
        float depth = 0;
        bool depthWritten = false;
        bool killed = false;
    };

    void Run(const Program& program, Environment& env, ShaderState& state);
}
