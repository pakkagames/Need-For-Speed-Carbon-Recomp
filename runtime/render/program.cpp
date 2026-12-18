#include "program.h"

#include "xenia/base/string_buffer.h"

namespace nfsc::render
{
    using namespace xe::gpu;
    using namespace xe::gpu::ucode;

    namespace
    {
        void noteRegister(Program& p, const InstructionOperand& o)
        {
            if (o.storage_source == InstructionStorageSource::kRegister)
                p.registerCount = std::max(p.registerCount, o.storage_index + 1);
        }
        void noteRegister(Program& p, const InstructionResult& r)
        {
            if (r.storage_target == InstructionStorageTarget::kRegister)
                p.registerCount = std::max(p.registerCount, r.storage_index + 1);
        }
    }

    std::shared_ptr<Program> Program::Build(xenos::ShaderType type, const uint32_t* bigEndianDwords, size_t count,
                                            uint64_t hash)
    {
        auto program = std::make_shared<Program>();
        program->type = type;
        program->hash = hash;
        Shader shader(type, hash, bigEndianDwords, count, std::endian::big);
        xe::StringBuffer disassembly;
        shader.AnalyzeUcode(disassembly);
        const uint32_t* dwords = shader.ucode_data().data();
        uint32_t pairs = shader.cf_pair_index_bound();
        program->cf.resize(pairs * 2);

        for (uint32_t i = 0; i < pairs; i++)
        {
            ControlFlowInstruction ab[2];
            UnpackControlFlowInstructions(dwords + i * 3, ab);
            for (uint32_t j = 0; j < 2; j++)
            {
                uint32_t index = i * 2 + j;
                CfNode& node = program->cf[index];
                const ControlFlowInstruction& cf = ab[j];
                bool isExec = false;
                switch (cf.opcode())
                {
                case ControlFlowOpcode::kExec:
                case ControlFlowOpcode::kExecEnd:
                    ParseControlFlowExec(cf.exec, index, node.exec);
                    isExec = true;
                    break;
                case ControlFlowOpcode::kCondExec:
                case ControlFlowOpcode::kCondExecEnd:
                case ControlFlowOpcode::kCondExecPredClean:
                case ControlFlowOpcode::kCondExecPredCleanEnd:
                    ParseControlFlowCondExec(cf.cond_exec, index, node.exec);
                    isExec = true;
                    break;
                case ControlFlowOpcode::kCondExecPred:
                case ControlFlowOpcode::kCondExecPredEnd:
                    ParseControlFlowCondExecPred(cf.cond_exec_pred, index, node.exec);
                    isExec = true;
                    break;
                case ControlFlowOpcode::kLoopStart:
                    node.kind = CfNode::Kind::LoopStart;
                    ParseControlFlowLoopStart(cf.loop_start, index, node.loopStart);
                    break;
                case ControlFlowOpcode::kLoopEnd:
                    node.kind = CfNode::Kind::LoopEnd;
                    ParseControlFlowLoopEnd(cf.loop_end, index, node.loopEnd);
                    break;
                case ControlFlowOpcode::kCondCall:
                    node.kind = CfNode::Kind::Call;
                    ParseControlFlowCondCall(cf.cond_call, index, node.call);
                    break;
                case ControlFlowOpcode::kReturn:
                    node.kind = CfNode::Kind::Return;
                    break;
                case ControlFlowOpcode::kCondJmp:
                    node.kind = CfNode::Kind::Jump;
                    ParseControlFlowCondJmp(cf.cond_jmp, index, node.jump);
                    break;
                case ControlFlowOpcode::kAlloc:
                    node.kind = CfNode::Kind::Alloc;
                    break;
                default:
                    node.kind = CfNode::Kind::Nop;
                    break;
                }
                if (!isExec) continue;

                node.kind = CfNode::Kind::Exec;
                VertexFetchInstruction previousFull{};
                uint32_t sequence = node.exec.sequence;
                for (uint32_t offset = node.exec.instruction_address;
                     offset < node.exec.instruction_address + node.exec.instruction_count; ++offset, sequence >>= 2)
                {
                    if ((offset + 1) * 3 > shader.ucode_data().size()) break;
                    const uint32_t* op = dwords + offset * 3;
                    Op parsed{};
                    if (sequence & 1)
                    {
                        auto& fetch = *reinterpret_cast<const FetchInstruction*>(op);
                        if (fetch.opcode() == FetchOpcode::kVertexFetch)
                        {
                            parsed.kind = Op::Kind::VertexFetch;
                            if (ParseVertexFetchInstruction(fetch.vertex_fetch(), previousFull, parsed.vfetch))
                                previousFull = fetch.vertex_fetch();
                            noteRegister(*program, parsed.vfetch.operands[0]);
                            noteRegister(*program, parsed.vfetch.result);
                        }
                        else
                        {
                            parsed.kind = Op::Kind::TextureFetch;
                            ParseTextureFetchInstruction(fetch.texture_fetch(), parsed.tfetch);
                            noteRegister(*program, parsed.tfetch.operands[0]);
                            noteRegister(*program, parsed.tfetch.result);
                        }
                    }
                    else
                    {
                        parsed.kind = Op::Kind::Alu;
                        ParseAluInstruction(*reinterpret_cast<const AluInstruction*>(op), type, parsed.alu);
                        for (uint32_t k = 0; k < parsed.alu.vector_operand_count; k++) noteRegister(*program, parsed.alu.vector_operands[k]);
                        for (uint32_t k = 0; k < parsed.alu.scalar_operand_count; k++) noteRegister(*program, parsed.alu.scalar_operands[k]);
                        noteRegister(*program, parsed.alu.vector_and_constant_result);
                        noteRegister(*program, parsed.alu.scalar_result);
                    }
                    node.ops.push_back(parsed);
                }
            }
        }
        return program;
    }
}
