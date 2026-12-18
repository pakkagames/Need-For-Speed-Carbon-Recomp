#include "interpreter.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace nfsc::render
{
    using namespace xe::gpu;
    using namespace xe::gpu::ucode;

    namespace
    {
        // Xenos multiplies follow the Direct3D 9 rule that 0 times anything (even inf or NaN) is 0.
        inline float mulz(float a, float b) { return (a == 0.0f || b == 0.0f) ? 0.0f : a * b; }
        inline float saturate(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : (x != x ? 0.0f : x)); }

        struct Machine
        {
            const Program& program;
            Environment& env;
            ShaderState& s;
            float ps = 0.0f;      // previous scalar result
            bool p0 = false;      // predicate
            int a0 = 0;           // address register
            int aL = 0;           // loop address register
            struct Loop { int counter; int aL; int step; };
            Loop loops[4];
            int loopDepth = 0;
            int callStack[4];
            int callDepth = 0;

            bool boolConstant(uint32_t i) const
            {
                return env.boolConstants && ((env.boolConstants[i >> 5] >> (i & 31)) & 1);
            }

            int indexFor(InstructionStorageAddressingMode mode, uint32_t index) const
            {
                switch (mode)
                {
                case InstructionStorageAddressingMode::kAddressRegisterRelative: return int(index) + a0;
                case InstructionStorageAddressingMode::kLoopRelative: return int(index) + aL;
                default: return int(index);
                }
            }

            Float4 read(const InstructionOperand& o) const
            {
                Float4 raw{ { 0, 0, 0, 0 } };
                int index = indexFor(o.storage_addressing_mode, o.storage_index);
                switch (o.storage_source)
                {
                case InstructionStorageSource::kRegister:
                    raw = s.r[index & 63];
                    break;
                case InstructionStorageSource::kConstantFloat:
                    if (env.constants && index >= 0 && index < 256)
                        for (int i = 0; i < 4; i++) raw[i] = env.constants[index * 4 + i];
                    break;
                default:
                    break;
                }
                Float4 out;
                for (uint32_t i = 0; i < 4; i++)
                {
                    SwizzleSource c = o.GetComponent(i);
                    float v = c == SwizzleSource::k0 ? 0.0f : c == SwizzleSource::k1 ? 1.0f : raw[int(c)];
                    if (o.is_absolute_value) v = std::fabs(v);
                    if (o.is_negated) v = -v;
                    out[int(i)] = v;
                }
                return out;
            }

            void write(const InstructionResult& r, const Float4& value)
            {
                uint32_t mask = r.GetUsedWriteMask();
                if (!mask) return;
                Float4* target = nullptr;
                int index = indexFor(r.storage_addressing_mode, r.storage_index);
                switch (r.storage_target)
                {
                case InstructionStorageTarget::kRegister: target = &s.r[index & 63]; break;
                case InstructionStorageTarget::kInterpolator: if (index >= 0 && index < 16) target = &s.interpolators[index]; break;
                case InstructionStorageTarget::kPosition: target = &s.position; break;
                case InstructionStorageTarget::kPointSizeEdgeFlagKillVertex: target = &s.pointSizeEdgeKill; break;
                case InstructionStorageTarget::kColor: if (index >= 0 && index < 4) target = &s.colors[index]; break;
                case InstructionStorageTarget::kDepth:
                {
                    SwizzleSource c = r.components[0];
                    float v = c == SwizzleSource::k0 ? 0.0f : c == SwizzleSource::k1 ? 1.0f : value[int(c)];
                    s.depth = r.is_clamped ? saturate(v) : v;
                    s.depthWritten = true;
                    return;
                }
                default: return;  // memory export: not modelled
                }
                if (!target) return;
                for (int i = 0; i < 4; i++)
                {
                    if (!(mask & (1u << i))) continue;
                    SwizzleSource c = r.components[i];
                    float v = c == SwizzleSource::k0 ? 0.0f : c == SwizzleSource::k1 ? 1.0f : value[int(c)];
                    (*target)[i] = r.is_clamped ? saturate(v) : v;
                }
            }

            static Float4 splat(float x) { Float4 f{}; f[0] = f[1] = f[2] = f[3] = x; return f; }

            Float4 vectorOp(const ParsedAluInstruction& op, const Float4* a)
            {
                Float4 d{ { 0, 0, 0, 0 } };
                const Float4& x = a[0];
                const Float4& y = a[1];
                const Float4& z = a[2];
                switch (op.vector_opcode)
                {
                case AluVectorOpcode::kAdd: for (int i = 0; i < 4; i++) d[i] = x[i] + y[i]; break;
                case AluVectorOpcode::kMul: for (int i = 0; i < 4; i++) d[i] = mulz(x[i], y[i]); break;
                case AluVectorOpcode::kMax: for (int i = 0; i < 4; i++) d[i] = x[i] >= y[i] ? x[i] : y[i]; break;
                case AluVectorOpcode::kMin: for (int i = 0; i < 4; i++) d[i] = x[i] < y[i] ? x[i] : y[i]; break;
                case AluVectorOpcode::kSeq: for (int i = 0; i < 4; i++) d[i] = x[i] == y[i] ? 1.0f : 0.0f; break;
                case AluVectorOpcode::kSgt: for (int i = 0; i < 4; i++) d[i] = x[i] > y[i] ? 1.0f : 0.0f; break;
                case AluVectorOpcode::kSge: for (int i = 0; i < 4; i++) d[i] = x[i] >= y[i] ? 1.0f : 0.0f; break;
                case AluVectorOpcode::kSne: for (int i = 0; i < 4; i++) d[i] = x[i] != y[i] ? 1.0f : 0.0f; break;
                case AluVectorOpcode::kFrc: for (int i = 0; i < 4; i++) d[i] = x[i] - std::floor(x[i]); break;
                case AluVectorOpcode::kTrunc: for (int i = 0; i < 4; i++) d[i] = std::trunc(x[i]); break;
                case AluVectorOpcode::kFloor: for (int i = 0; i < 4; i++) d[i] = std::floor(x[i]); break;
                case AluVectorOpcode::kMad: for (int i = 0; i < 4; i++) d[i] = mulz(x[i], y[i]) + z[i]; break;
                case AluVectorOpcode::kCndEq: for (int i = 0; i < 4; i++) d[i] = x[i] == 0.0f ? y[i] : z[i]; break;
                case AluVectorOpcode::kCndGe: for (int i = 0; i < 4; i++) d[i] = x[i] >= 0.0f ? y[i] : z[i]; break;
                case AluVectorOpcode::kCndGt: for (int i = 0; i < 4; i++) d[i] = x[i] > 0.0f ? y[i] : z[i]; break;
                case AluVectorOpcode::kDp4:
                    d = splat(mulz(x[0], y[0]) + mulz(x[1], y[1]) + mulz(x[2], y[2]) + mulz(x[3], y[3]));
                    break;
                case AluVectorOpcode::kDp3: d = splat(mulz(x[0], y[0]) + mulz(x[1], y[1]) + mulz(x[2], y[2])); break;
                case AluVectorOpcode::kDp2Add: d = splat(mulz(x[0], y[0]) + mulz(x[1], y[1]) + z[0]); break;
                case AluVectorOpcode::kCube:
                {
                    // cube dest, src0.zzxy, src1.yxz: src0 = (z, z, x, y), src1 = (y, x, z).
                    float vx = x[2], vy = x[3], vz = x[0];
                    float ax = std::fabs(vx), ay = std::fabs(vy), az = std::fabs(vz);
                    float sc, tc, ma, face;
                    if (az >= ax && az >= ay) { sc = vz < 0 ? -vx : vx; tc = -vy; ma = 2 * vz; face = vz < 0 ? 5.0f : 4.0f; }
                    else if (ay >= ax) { sc = vx; tc = vy < 0 ? -vz : vz; ma = 2 * vy; face = vy < 0 ? 3.0f : 2.0f; }
                    else { sc = vx < 0 ? vz : -vz; tc = -vy; ma = 2 * vx; face = vx < 0 ? 1.0f : 0.0f; }
                    d[0] = tc; d[1] = sc; d[2] = ma; d[3] = face;
                    break;
                }
                case AluVectorOpcode::kMax4: d = splat(std::max(std::max(x[0], x[1]), std::max(x[2], x[3]))); break;
                case AluVectorOpcode::kSetpEqPush:
                    p0 = x[3] == 0.0f && y[3] == 0.0f;
                    d = splat((x[0] == 0.0f && y[0] == 0.0f) ? 0.0f : x[0] + 1.0f);
                    break;
                case AluVectorOpcode::kSetpNePush:
                    p0 = x[3] == 0.0f && y[3] != 0.0f;
                    d = splat((x[0] == 0.0f && y[0] != 0.0f) ? 0.0f : x[0] + 1.0f);
                    break;
                case AluVectorOpcode::kSetpGtPush:
                    p0 = x[3] == 0.0f && y[3] > 0.0f;
                    d = splat((x[0] == 0.0f && y[0] > 0.0f) ? 0.0f : x[0] + 1.0f);
                    break;
                case AluVectorOpcode::kSetpGePush:
                    p0 = x[3] == 0.0f && y[3] >= 0.0f;
                    d = splat((x[0] == 0.0f && y[0] >= 0.0f) ? 0.0f : x[0] + 1.0f);
                    break;
                case AluVectorOpcode::kKillEq:
                    if (x[0] == y[0] || x[1] == y[1] || x[2] == y[2] || x[3] == y[3]) { s.killed = true; d = splat(1); } else d = splat(0);
                    break;
                case AluVectorOpcode::kKillGt:
                    if (x[0] > y[0] || x[1] > y[1] || x[2] > y[2] || x[3] > y[3]) { s.killed = true; d = splat(1); } else d = splat(0);
                    break;
                case AluVectorOpcode::kKillGe:
                    if (x[0] >= y[0] || x[1] >= y[1] || x[2] >= y[2] || x[3] >= y[3]) { s.killed = true; d = splat(1); } else d = splat(0);
                    break;
                case AluVectorOpcode::kKillNe:
                    if (x[0] != y[0] || x[1] != y[1] || x[2] != y[2] || x[3] != y[3]) { s.killed = true; d = splat(1); } else d = splat(0);
                    break;
                case AluVectorOpcode::kDst: d[0] = 1.0f; d[1] = mulz(x[1], y[1]); d[2] = x[2]; d[3] = y[3]; break;
                case AluVectorOpcode::kMaxA:
                    a0 = int(std::clamp(std::floor(x[3] + 0.5f), -256.0f, 255.0f));
                    for (int i = 0; i < 4; i++) d[i] = x[i] >= y[i] ? x[i] : y[i];
                    break;
                default: break;
                }
                return d;
            }

            float scalarOp(const ParsedAluInstruction& op, float a, float b, bool& writes)
            {
                writes = true;
                switch (op.scalar_opcode)
                {
                case AluScalarOpcode::kAdds: return a + b;
                case AluScalarOpcode::kAddsPrev: return a + ps;
                case AluScalarOpcode::kMuls: return mulz(a, b);
                case AluScalarOpcode::kMulsPrev: return mulz(a, ps);
                case AluScalarOpcode::kMulsPrev2:
                    return (ps == -FLT_MAX || !std::isfinite(ps) || !std::isfinite(b) || b <= 0) ? -FLT_MAX : mulz(a, ps);
                case AluScalarOpcode::kMaxs: return a >= b ? a : b;
                case AluScalarOpcode::kMins: return a < b ? a : b;
                case AluScalarOpcode::kSeqs: return a == 0.0f ? 1.0f : 0.0f;
                case AluScalarOpcode::kSgts: return a > 0.0f ? 1.0f : 0.0f;
                case AluScalarOpcode::kSges: return a >= 0.0f ? 1.0f : 0.0f;
                case AluScalarOpcode::kSnes: return a != 0.0f ? 1.0f : 0.0f;
                case AluScalarOpcode::kFrcs: return a - std::floor(a);
                case AluScalarOpcode::kTruncs: return std::trunc(a);
                case AluScalarOpcode::kFloors: return std::floor(a);
                case AluScalarOpcode::kExp: return a == 0.0f ? 1.0f : std::exp2(a);
                case AluScalarOpcode::kLogc: { float t = a == 1.0f ? 0.0f : std::log2(a); return std::isinf(t) && t < 0 ? -FLT_MAX : t; }
                case AluScalarOpcode::kLog: return a == 1.0f ? 0.0f : std::log2(a);
                case AluScalarOpcode::kRcpc: { float t = a == 1.0f ? 1.0f : 1.0f / a; return std::isinf(t) ? (t < 0 ? -FLT_MAX : FLT_MAX) : t; }
                case AluScalarOpcode::kRcpf: { float t = a == 1.0f ? 1.0f : 1.0f / a; return std::isinf(t) ? (t < 0 ? -0.0f : 0.0f) : t; }
                case AluScalarOpcode::kRcp: return a == 1.0f ? 1.0f : 1.0f / a;
                case AluScalarOpcode::kRsqc: { float t = a == 1.0f ? 1.0f : 1.0f / std::sqrt(a); return std::isinf(t) ? (t < 0 ? -FLT_MAX : FLT_MAX) : t; }
                case AluScalarOpcode::kRsqf: { float t = a == 1.0f ? 1.0f : 1.0f / std::sqrt(a); return std::isinf(t) ? (t < 0 ? -0.0f : 0.0f) : t; }
                case AluScalarOpcode::kRsq: return a == 1.0f ? 1.0f : 1.0f / std::sqrt(a);
                case AluScalarOpcode::kMaxAs: a0 = int(std::clamp(std::floor(a + 0.5f), -256.0f, 255.0f)); return a >= b ? a : b;
                case AluScalarOpcode::kMaxAsf: a0 = int(std::clamp(std::floor(a), -256.0f, 255.0f)); return a >= b ? a : b;
                case AluScalarOpcode::kSubs: return a - b;
                case AluScalarOpcode::kSubsPrev: return a - ps;
                case AluScalarOpcode::kSetpEq: p0 = a == 0.0f; return p0 ? 0.0f : 1.0f;
                case AluScalarOpcode::kSetpNe: p0 = a != 0.0f; return p0 ? 0.0f : 1.0f;
                case AluScalarOpcode::kSetpGt: p0 = a > 0.0f; return p0 ? 0.0f : 1.0f;
                case AluScalarOpcode::kSetpGe: p0 = a >= 0.0f; return p0 ? 0.0f : 1.0f;
                case AluScalarOpcode::kSetpInv: p0 = a == 1.0f; return p0 ? 0.0f : (a == 0.0f ? 1.0f : a);
                case AluScalarOpcode::kSetpPop: p0 = a - 1.0f <= 0.0f; return p0 ? 0.0f : a - 1.0f;
                case AluScalarOpcode::kSetpClr: p0 = false; return FLT_MAX;
                case AluScalarOpcode::kSetpRstr: p0 = a == 0.0f; return p0 ? 0.0f : a;
                case AluScalarOpcode::kKillsEq: if (a == 0.0f) { s.killed = true; return 1.0f; } return 0.0f;
                case AluScalarOpcode::kKillsGt: if (a > 0.0f) { s.killed = true; return 1.0f; } return 0.0f;
                case AluScalarOpcode::kKillsGe: if (a >= 0.0f) { s.killed = true; return 1.0f; } return 0.0f;
                case AluScalarOpcode::kKillsNe: if (a != 0.0f) { s.killed = true; return 1.0f; } return 0.0f;
                case AluScalarOpcode::kKillsOne: if (a == 1.0f) { s.killed = true; return 1.0f; } return 0.0f;
                case AluScalarOpcode::kSqrt: return std::sqrt(a);
                case AluScalarOpcode::kMulsc0: case AluScalarOpcode::kMulsc1: return mulz(a, b);
                case AluScalarOpcode::kAddsc0: case AluScalarOpcode::kAddsc1: return a + b;
                case AluScalarOpcode::kSubsc0: case AluScalarOpcode::kSubsc1: return a - b;
                case AluScalarOpcode::kSin: return std::sin(a);
                case AluScalarOpcode::kCos: return std::cos(a);
                case AluScalarOpcode::kRetainPrev: writes = false; return ps;
                default: return ps;
                }
            }

            void alu(const ParsedAluInstruction& op)
            {
                if (op.is_predicated && p0 != op.predicate_condition) return;
                // Both halves read their sources before either writes.
                Float4 vectorSources[3] = {};
                for (uint32_t i = 0; i < op.vector_operand_count && i < 3; i++) vectorSources[i] = read(op.vector_operands[i]);
                float a = 0, b = 0;
                if (op.scalar_operand_count >= 1)
                {
                    Float4 s0 = read(op.scalar_operands[0]);
                    a = s0[0];
                    b = op.scalar_operands[0].component_count >= 2 ? s0[1] : s0[0];
                }
                if (op.scalar_operand_count >= 2) b = read(op.scalar_operands[1])[0];

                Float4 vector = vectorOp(op, vectorSources);
                bool scalarWrites;
                float scalar = scalarOp(op, a, b, scalarWrites);
                write(op.vector_and_constant_result, vector);
                write(op.scalar_result, splat(scalar));
                ps = scalar;
            }

            void vfetch(const ParsedVertexFetchInstruction& op)
            {
                if (op.is_predicated && p0 != op.predicate_condition) return;
                float index = read(op.operands[0])[0];
                uint32_t constant = op.operands[1].storage_index;
                Float4 value = env.VertexFetch(op, constant, index);
                write(op.result, value);
            }

            void tfetch(const ParsedTextureFetchInstruction& op)
            {
                if (op.is_predicated && p0 != op.predicate_condition) return;
                if (!op.has_result()) return;  // gradient and LOD setters
                Float4 coordinates = read(op.operands[0]);
                uint32_t constant = op.operands[1].storage_index;
                write(op.result, env.TextureFetch(op, constant, coordinates));
            }

            void run()
            {
                const auto& cf = program.cf;
                int pc = 0;
                for (int steps = 0; pc >= 0 && pc < int(cf.size()) && steps < 4096; steps++)
                {
                    const CfNode& node = cf[pc];
                    int next = pc + 1;
                    switch (node.kind)
                    {
                    case CfNode::Kind::Exec:
                    {
                        const auto& e = node.exec;
                        bool run = true;
                        if (e.type == ParsedExecInstruction::Type::kConditional) run = boolConstant(e.bool_constant_index) == e.condition;
                        else if (e.type == ParsedExecInstruction::Type::kPredicated) run = p0 == e.condition;
                        if (run)
                            for (const Op& op : node.ops)
                            {
                                switch (op.kind)
                                {
                                case Op::Kind::Alu: alu(op.alu); break;
                                case Op::Kind::VertexFetch: vfetch(op.vfetch); break;
                                case Op::Kind::TextureFetch: tfetch(op.tfetch); break;
                                }
                            }
                        if (e.is_end) return;
                        break;
                    }
                    case CfNode::Kind::LoopStart:
                    {
                        uint32_t c = env.loopConstants ? env.loopConstants[node.loopStart.loop_constant_index & 31] : 0;
                        int count = int(c & 0xFF), start = int((c >> 8) & 0xFF), step = int(int8_t((c >> 16) & 0xFF));
                        if (loopDepth < 4)
                        {
                            loops[loopDepth++] = { count, aL, step };
                            aL = node.loopStart.is_repeat ? aL : start;
                        }
                        if (count == 0)
                        {
                            loopDepth--;
                            aL = loops[loopDepth].aL;
                            next = int(node.loopStart.loop_skip_address);
                        }
                        break;
                    }
                    case CfNode::Kind::LoopEnd:
                    {
                        if (loopDepth == 0) break;
                        Loop& l = loops[loopDepth - 1];
                        l.counter--;
                        aL += l.step;
                        bool breakOut = node.loopEnd.is_predicated_break && p0 == node.loopEnd.predicate_condition;
                        if (l.counter > 0 && !breakOut) next = int(node.loopEnd.loop_body_address);
                        else { aL = l.aL; loopDepth--; }
                        break;
                    }
                    case CfNode::Kind::Call:
                    {
                        const auto& c = node.call;
                        bool take = c.type == ParsedCallInstruction::Type::kUnconditional ||
                                    (c.type == ParsedCallInstruction::Type::kConditional && boolConstant(c.bool_constant_index) == c.condition) ||
                                    (c.type == ParsedCallInstruction::Type::kPredicated && p0 == c.condition);
                        if (take && callDepth < 4) { callStack[callDepth++] = pc + 1; next = int(c.target_address); }
                        break;
                    }
                    case CfNode::Kind::Return:
                        if (callDepth > 0) next = callStack[--callDepth];
                        else return;
                        break;
                    case CfNode::Kind::Jump:
                    {
                        const auto& j = node.jump;
                        bool take = j.type == ParsedJumpInstruction::Type::kUnconditional ||
                                    (j.type == ParsedJumpInstruction::Type::kConditional && boolConstant(j.bool_constant_index) == j.condition) ||
                                    (j.type == ParsedJumpInstruction::Type::kPredicated && p0 == j.condition);
                        if (take) next = int(j.target_address);
                        break;
                    }
                    default: break;
                    }
                    pc = next;
                }
            }
        };
    }

    void Run(const Program& program, Environment& env, ShaderState& state)
    {
        Machine m{ program, env, state };
        m.run();
    }
}
