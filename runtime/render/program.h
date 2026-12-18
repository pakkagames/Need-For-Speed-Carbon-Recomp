#pragma once
// A Xenos shader program, parsed for the interpreter.
//
// The microcode is decoded by Xenia's shader front end (third_party/xenia). This file walks its
// control flow into a list indexed by control-flow address, with the instructions of each exec block
// already parsed, so running the program needs no decoding.
#include <cstdint>
#include <memory>
#include <vector>

#include "xenia/gpu/shader.h"

namespace nfsc::render
{
    namespace xg = xe::gpu;

    struct Op
    {
        enum class Kind { Alu, VertexFetch, TextureFetch } kind;
        xg::ParsedAluInstruction alu;
        xg::ParsedVertexFetchInstruction vfetch;
        xg::ParsedTextureFetchInstruction tfetch;
    };

    struct CfNode
    {
        enum class Kind { Nop, Exec, LoopStart, LoopEnd, Call, Return, Jump, Alloc } kind = Kind::Nop;
        xg::ParsedExecInstruction exec;
        std::vector<Op> ops;
        xg::ParsedLoopStartInstruction loopStart;
        xg::ParsedLoopEndInstruction loopEnd;
        xg::ParsedCallInstruction call;
        xg::ParsedJumpInstruction jump;
    };

    struct Program
    {
        xg::xenos::ShaderType type;
        uint64_t hash = 0;
        std::vector<CfNode> cf;  // by control-flow index
        uint32_t registerCount = 0;  // highest temp register used + 1 (at least the interpolators read)

        // dwords: the microcode as the GPU reads it (big-endian in guest memory).
        static std::shared_ptr<Program> Build(xg::xenos::ShaderType type, const uint32_t* bigEndianDwords, size_t count,
                                              uint64_t hash);
    };
}
