// Runs the generated instruction code on random inputs and compares it with reference implementations
// written from the PowerPC/AltiVec definitions, in PowerPC element order (element 0 = most significant).
// XenonRecomp keeps vector registers element-reversed, so PowerPC element k of a halfword vector is u16[7 - k].
#include <ppc_config.h>
#include <ppc_context.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

// ops are the operands as the disassembler decoded them, needed for the VMX128 register encoding.
struct GeneratedTest { const char* name; uint32_t address; uint32_t word; void (*fn)(PPCContext&, uint8_t*); int32_t ops[4]; };
#include "insn_tests_generated.inc"

// PPCContext stores registers as named fields, so index them through a switch.
static PPCRegister& R(PPCContext& c, int i) {
	switch (i) {
	case 0: return c.r0;
	case 1: return c.r1;
	case 2: return c.r2;
	case 3: return c.r3;
	case 4: return c.r4;
	case 5: return c.r5;
	case 6: return c.r6;
	case 7: return c.r7;
	case 8: return c.r8;
	case 9: return c.r9;
	case 10: return c.r10;
	case 11: return c.r11;
	case 12: return c.r12;
	case 13: return c.r13;
	case 14: return c.r14;
	case 15: return c.r15;
	case 16: return c.r16;
	case 17: return c.r17;
	case 18: return c.r18;
	case 19: return c.r19;
	case 20: return c.r20;
	case 21: return c.r21;
	case 22: return c.r22;
	case 23: return c.r23;
	case 24: return c.r24;
	case 25: return c.r25;
	case 26: return c.r26;
	case 27: return c.r27;
	case 28: return c.r28;
	case 29: return c.r29;
	case 30: return c.r30;
	case 31: return c.r31;
	}
	return c.r0;
}
static PPCVRegister& V(PPCContext& c, int i) {
	switch (i) {
	case 0: return c.v0;
	case 1: return c.v1;
	case 2: return c.v2;
	case 3: return c.v3;
	case 4: return c.v4;
	case 5: return c.v5;
	case 6: return c.v6;
	case 7: return c.v7;
	case 8: return c.v8;
	case 9: return c.v9;
	case 10: return c.v10;
	case 11: return c.v11;
	case 12: return c.v12;
	case 13: return c.v13;
	case 14: return c.v14;
	case 15: return c.v15;
	case 16: return c.v16;
	case 17: return c.v17;
	case 18: return c.v18;
	case 19: return c.v19;
	case 20: return c.v20;
	case 21: return c.v21;
	case 22: return c.v22;
	case 23: return c.v23;
	case 24: return c.v24;
	case 25: return c.v25;
	case 26: return c.v26;
	case 27: return c.v27;
	case 28: return c.v28;
	case 29: return c.v29;
	case 30: return c.v30;
	case 31: return c.v31;
	case 32: return c.v32;
	case 33: return c.v33;
	case 34: return c.v34;
	case 35: return c.v35;
	case 36: return c.v36;
	case 37: return c.v37;
	case 38: return c.v38;
	case 39: return c.v39;
	case 40: return c.v40;
	case 41: return c.v41;
	case 42: return c.v42;
	case 43: return c.v43;
	case 44: return c.v44;
	case 45: return c.v45;
	case 46: return c.v46;
	case 47: return c.v47;
	case 48: return c.v48;
	case 49: return c.v49;
	case 50: return c.v50;
	case 51: return c.v51;
	case 52: return c.v52;
	case 53: return c.v53;
	case 54: return c.v54;
	case 55: return c.v55;
	case 56: return c.v56;
	case 57: return c.v57;
	case 58: return c.v58;
	case 59: return c.v59;
	case 60: return c.v60;
	case 61: return c.v61;
	case 62: return c.v62;
	case 63: return c.v63;
	case 64: return c.v64;
	case 65: return c.v65;
	case 66: return c.v66;
	case 67: return c.v67;
	case 68: return c.v68;
	case 69: return c.v69;
	case 70: return c.v70;
	case 71: return c.v71;
	case 72: return c.v72;
	case 73: return c.v73;
	case 74: return c.v74;
	case 75: return c.v75;
	case 76: return c.v76;
	case 77: return c.v77;
	case 78: return c.v78;
	case 79: return c.v79;
	case 80: return c.v80;
	case 81: return c.v81;
	case 82: return c.v82;
	case 83: return c.v83;
	case 84: return c.v84;
	case 85: return c.v85;
	case 86: return c.v86;
	case 87: return c.v87;
	case 88: return c.v88;
	case 89: return c.v89;
	case 90: return c.v90;
	case 91: return c.v91;
	case 92: return c.v92;
	case 93: return c.v93;
	case 94: return c.v94;
	case 95: return c.v95;
	case 96: return c.v96;
	case 97: return c.v97;
	case 98: return c.v98;
	case 99: return c.v99;
	case 100: return c.v100;
	case 101: return c.v101;
	case 102: return c.v102;
	case 103: return c.v103;
	case 104: return c.v104;
	case 105: return c.v105;
	case 106: return c.v106;
	case 107: return c.v107;
	case 108: return c.v108;
	case 109: return c.v109;
	case 110: return c.v110;
	case 111: return c.v111;
	case 112: return c.v112;
	case 113: return c.v113;
	case 114: return c.v114;
	case 115: return c.v115;
	case 116: return c.v116;
	case 117: return c.v117;
	case 118: return c.v118;
	case 119: return c.v119;
	case 120: return c.v120;
	case 121: return c.v121;
	case 122: return c.v122;
	case 123: return c.v123;
	case 124: return c.v124;
	case 125: return c.v125;
	case 126: return c.v126;
	case 127: return c.v127;
	}
	return c.v0;
}
static PPCRegister& F(PPCContext& c, int i) {
	switch (i) {
	case 0: return c.f0;
	case 1: return c.f1;
	case 2: return c.f2;
	case 3: return c.f3;
	case 4: return c.f4;
	case 5: return c.f5;
	case 6: return c.f6;
	case 7: return c.f7;
	case 8: return c.f8;
	case 9: return c.f9;
	case 10: return c.f10;
	case 11: return c.f11;
	case 12: return c.f12;
	case 13: return c.f13;
	case 14: return c.f14;
	case 15: return c.f15;
	case 16: return c.f16;
	case 17: return c.f17;
	case 18: return c.f18;
	case 19: return c.f19;
	case 20: return c.f20;
	case 21: return c.f21;
	case 22: return c.f22;
	case 23: return c.f23;
	case 24: return c.f24;
	case 25: return c.f25;
	case 26: return c.f26;
	case 27: return c.f27;
	case 28: return c.f28;
	case 29: return c.f29;
	case 30: return c.f30;
	case 31: return c.f31;
	}
	return c.f0;
}
static PPCCRRegister& CR(PPCContext& c, int i) {
	switch (i) {
	case 0: return c.cr0;
	case 1: return c.cr1;
	case 2: return c.cr2;
	case 3: return c.cr3;
	case 4: return c.cr4;
	case 5: return c.cr5;
	case 6: return c.cr6;
	case 7: return c.cr7;
	}
	return c.cr0;
}
static uint8_t& CRB(PPCContext& c, int b) { auto& f = CR(c, b / 4); switch (b % 4) { case 0: return f.lt; case 1: return f.gt; case 2: return f.eq; } return f.so; }
static const PPCRegister& R(const PPCContext& c, int i) { return R(const_cast<PPCContext&>(c), i); }
static const PPCVRegister& V(const PPCContext& c, int i) { return V(const_cast<PPCContext&>(c), i); }

// ---- Element access in PowerPC order ----
static int8_t   sb(const PPCVRegister& r, int k) { return r.s8[15 - k]; }
static uint8_t  ub(const PPCVRegister& r, int k) { return r.u8[15 - k]; }
static int16_t  sh(const PPCVRegister& r, int k) { return r.s16[7 - k]; }
static uint16_t uh(const PPCVRegister& r, int k) { return r.u16[7 - k]; }
static int32_t  sw(const PPCVRegister& r, int k) { return r.s32[3 - k]; }
static uint32_t uw(const PPCVRegister& r, int k) { return r.u32[3 - k]; }
static float    fw(const PPCVRegister& r, int k) { return r.f32[3 - k]; }
static void setb(PPCVRegister& r, int k, uint8_t x)  { r.u8[15 - k] = x; }
static void seth(PPCVRegister& r, int k, uint16_t x) { r.u16[7 - k] = x; }
static void setw(PPCVRegister& r, int k, uint32_t x) { r.u32[3 - k] = x; }

template<class T> static T sat(int64_t x, int64_t lo, int64_t hi) { return T(x < lo ? lo : x > hi ? hi : x); }

// ---- Operand fields ----
static int fD(uint32_t w) { return (w >> 21) & 31; }
static int fA(uint32_t w) { return (w >> 16) & 31; }
static int fB(uint32_t w) { return (w >> 11) & 31; }
static int simm5(uint32_t w) { int x = fA(w); return x & 0x10 ? x - 32 : x; }

// Returns false if the instruction has no reference (it's then only run, to check it doesn't crash).
// cr6 holds the expected (all true, none true) flags for record-form compares.
struct Expected { PPCVRegister v; uint64_t r; bool vec; bool cr6; bool all; bool none; int dreg = -1; bool store; uint32_t storedBits; int crbit = -1; };

static bool reference(const std::string& name, uint32_t w, const int32_t* ops, const PPCContext& in, Expected& e)
{
    // VMX128 forms: registers come from the decoded operands.
    if (name == "vsel128")
    {
        // vsel128 vD, vA, vB, vD: each result bit comes from vB where the control (old vD) is 1, else from vA.
        const PPCVRegister& a = V(in, ops[1]); const PPCVRegister& b = V(in, ops[2]); const PPCVRegister& c = V(in, ops[3]);
        e = {}; e.vec = true; e.dreg = ops[0];
        for (int k = 0; k < 4; k++) setw(e.v, k, (uw(a, k) & ~uw(c, k)) | (uw(b, k) & uw(c, k)));
        return true;
    }
    if (name == "vcfpuxws128")
    {
        const PPCVRegister& b = V(in, ops[1]);
        e = {}; e.vec = true; e.dreg = ops[0];
        for (int k = 0; k < 4; k++)
        {
            double x = double(fw(b, k)) * double(1u << ops[2]);
            setw(e.v, k, std::isnan(x) || x <= 0 ? 0u : x >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t(x));
        }
        return true;
    }
    if (name == "cror" || name == "crorc")
    {
        // crbD = crbA | crbB  (crorc: crbA | !crbB). Operands are condition-register bit numbers.
        auto& c = const_cast<PPCContext&>(in);
        e = {}; e.crbit = ops[0];
        e.r = CRB(c, ops[1]) | (name == "crorc" ? !CRB(c, ops[2]) : CRB(c, ops[2]));
        return true;
    }
    if (name == "stfsu")
    {
        // stfsu fS, d(rA): store fS as a single at rA + d, then rA = rA + d.
        e = {}; e.store = true; e.dreg = ops[2];
        e.r = R(in, ops[2]).u32 + uint32_t(ops[1]);
        float f = float(F(const_cast<PPCContext&>(in), ops[0]).f64);
        std::memcpy(&e.storedBits, &f, 4);
        return true;
    }
    const PPCVRegister& a = V(in, fA(w));
    const PPCVRegister& b = V(in, fB(w));
    PPCVRegister d{};
    e = {};
    e.vec = true;
    std::string n = name;
    bool record = !n.empty() && n.back() == '.';
    if (record) n.pop_back();

    auto mask_flags = [&](int count, auto lane) {
        bool all = true, none = true;
        for (int k = 0; k < count; k++) { bool t = lane(k); all &= t; none &= !t; }
        e.cr6 = record; e.all = all; e.none = none;
    };

    if (n == "vslh")      for (int k = 0; k < 8; k++) seth(d, k, uint16_t(uh(a, k) << (uh(b, k) & 15)));
    else if (n == "vsrh") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(uh(a, k) >> (uh(b, k) & 15)));
    else if (n == "vsrah") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(sh(a, k) >> (uh(b, k) & 15)));
    else if (n == "vsrab") for (int k = 0; k < 16; k++) setb(d, k, uint8_t(sb(a, k) >> (ub(b, k) & 7)));
    else if (n == "vrlh") for (int k = 0; k < 8; k++) { int s = uh(b, k) & 15; uint16_t x = uh(a, k); seth(d, k, uint16_t((x << s) | (x >> ((16 - s) & 15)))); }
    else if (n == "vspltish") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(int16_t(simm5(w))));
    else if (n == "vaddsbs") for (int k = 0; k < 16; k++) setb(d, k, uint8_t(sat<int8_t>(int(sb(a, k)) + sb(b, k), -128, 127)));
    else if (n == "vaddsws") for (int k = 0; k < 4; k++) setw(d, k, uint32_t(sat<int32_t>(int64_t(sw(a, k)) + sw(b, k), INT32_MIN, INT32_MAX)));
    else if (n == "vsubshs") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(sat<int16_t>(int(sh(a, k)) - sh(b, k), -32768, 32767)));
    else if (n == "vsububm") for (int k = 0; k < 16; k++) setb(d, k, uint8_t(ub(a, k) - ub(b, k)));
    else if (n == "vmaxsh") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(std::max(sh(a, k), sh(b, k))));
    else if (n == "vminsh") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(std::min(sh(a, k), sh(b, k))));
    else if (n == "vavguh") for (int k = 0; k < 8; k++) seth(d, k, uint16_t((uint32_t(uh(a, k)) + uh(b, k) + 1) >> 1));
    else if (n == "vandc") for (int k = 0; k < 4; k++) setw(d, k, uw(a, k) & ~uw(b, k));
    else if (n == "vcmpgtsh") { for (int k = 0; k < 8; k++) seth(d, k, sh(a, k) > sh(b, k) ? 0xFFFF : 0); mask_flags(8, [&](int k) { return sh(a, k) > sh(b, k); }); }
    else if (n == "vcmpgtsw") { for (int k = 0; k < 4; k++) setw(d, k, sw(a, k) > sw(b, k) ? ~0u : 0); mask_flags(4, [&](int k) { return sw(a, k) > sw(b, k); }); }
    else if (n == "vcmpequh") { for (int k = 0; k < 8; k++) seth(d, k, uh(a, k) == uh(b, k) ? 0xFFFF : 0); mask_flags(8, [&](int k) { return uh(a, k) == uh(b, k); }); }
    // Packs: the result's high half comes from vA, the low half from vB.
    else if (n == "vpkswss") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(sat<int16_t>(k < 4 ? sw(a, k) : sw(b, k - 4), -32768, 32767)));
    else if (n == "vpkswus") for (int k = 0; k < 8; k++) seth(d, k, uint16_t(sat<uint16_t>(k < 4 ? sw(a, k) : sw(b, k - 4), 0, 65535)));
    else if (n == "vpkshss") for (int k = 0; k < 16; k++) setb(d, k, uint8_t(sat<int8_t>(k < 8 ? sh(a, k) : sh(b, k - 8), -128, 127)));
    else if (n == "vpkuhus") for (int k = 0; k < 16; k++) setb(d, k, uint8_t(sat<uint8_t>(k < 8 ? uh(a, k) : uh(b, k - 8), 0, 255)));
    else if (n == "vctuxs")
    {
        int uimm = fA(w);
        for (int k = 0; k < 4; k++)
        {
            double x = double(fw(b, k)) * double(1u << uimm);
            setw(d, k, std::isnan(x) || x <= 0 ? 0u : x >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t(x));
        }
    }
    else if (n == "eqv")   { e.vec = false; e.r = ~(R(in, fD(w)).u64 ^ R(in, fB(w)).u64); }
    else if (n == "mulhd") { e.vec = false; e.r = uint64_t(int64_t((__int128_t(R(in, fA(w)).s64) * __int128_t(R(in, fB(w)).s64)) >> 64)); }
    else if (n == "mulhdu"){ e.vec = false; e.r = uint64_t((__uint128_t(R(in, fA(w)).u64) * R(in, fB(w)).u64) >> 64); }
    else return false;

    e.v = d;
    return true;
}

static int resultReg(const std::string& name, uint32_t w)
{
    if (name.rfind("eqv", 0) == 0) return fA(w); // X-form: rA = ~(rS ^ rB)
    return fD(w);
}

static float randomFloat(std::mt19937& rng)
{
    switch (rng() % 6)
    {
    case 0: return std::nanf("");
    case 1: return -float(rng() % 1000) / 7.0f;
    case 2: return float(rng() % 70000) * 70000.0f;  // above the u32 range once scaled
    default: return float(rng() % 1000000) / 13.0f;
    }
}

int main()
{
    std::mt19937 rng(12345);
    std::vector<uint8_t> memory(0x10000 + 0x20);
    uint8_t* base = memory.data() + (0x20 - (uintptr_t(memory.data()) & 0x1F));
    int failed = 0, passed = 0, runOnly = 0;

    for (const auto& t : kGenerated)
    {
        std::string name = t.name;
        int failures = 0;
        bool hasRef = true;
        for (int iter = 0; iter < 2000 && failures < 3; iter++)
        {
            PPCContext ctx{};
            // The runtime must start csr from the host's float mode; a zero csr unmasks every float exception.
            ctx.fpscr.csr = ctx.fpscr.getcsr();
            for (int i = 0; i < 128; i++)
                for (int j = 0; j < 4; j++) V(ctx, i).u32[j] = rng();
            // Small shift amounts and edge values show up more often than pure random bits would give.
            if (iter % 4 == 0)
                for (int i = 0; i < 32; i++)
                    for (int j = 0; j < 8; j++)
                    {
                        static const uint16_t edge[] = { 0, 1, 0x7FFF, 0x8000, 0xFFFF, 0x00FF, 0x0100, 0x7F80 };
                        V(ctx, i).u16[j] = edge[rng() % 8];
                    }
            if (name == "vctuxs" || name == "vcfpuxws128")
                for (int i = 0; i < 128; i++)
                    for (int j = 0; j < 4; j++) V(ctx, i).f32[j] = randomFloat(rng);
            for (int i = 0; i < 32; i++) R(ctx, i).u64 = (uint64_t(rng()) << 32) | rng();
            for (int i = 0; i < 32; i++) F(ctx, i).f64 = double(randomFloat(rng));
            for (int b = 0; b < 32; b++) CRB(ctx, b) = rng() & 1;
            R(ctx, 1).u64 = 0x8000;  // keep any address computation inside the test memory
            for (int i = 2; i < 32; i++) R(ctx, i).u64 &= 0x7FF0;

            Expected e;
            hasRef = reference(name, t.word, t.ops, ctx, e);
            t.fn(ctx, base);
            if (!hasRef) break;

            int rd = e.dreg >= 0 ? e.dreg : resultReg(name, t.word);
            bool ok;
            if (e.crbit >= 0)
            {
                ok = (CRB(ctx, e.crbit) != 0) == (e.r != 0);
                if (!ok) { failures++; std::printf("FAIL %-10s bit %d got %d expected %d\n", t.name, e.crbit, CRB(ctx, e.crbit), int(e.r)); }
                continue;
            }
            if (e.store)
            {
                uint32_t addr = uint32_t(e.r);
                uint32_t got = __builtin_bswap32(*(uint32_t*)(base + addr));
                ok = R(ctx, rd).u32 == addr && got == e.storedBits;
                if (!ok) std::printf("FAIL %-10s rA got %08X expected %08X, stored %08X expected %08X\n", t.name, R(ctx, rd).u32, addr, got, e.storedBits);
                if (!ok) failures++;
                continue;
            }
            if (e.vec)
            {
                ok = std::memcmp(&V(ctx, rd), &e.v, 16) == 0;
                if (ok && e.cr6) ok = (ctx.cr6.lt == e.all) && (ctx.cr6.eq == e.none);
            }
            else ok = R(ctx, rd).u64 == e.r;

            if (!ok)
            {
                failures++;
                std::printf("FAIL %-10s (word %08X, from %08X)\n", t.name, t.word, t.address);
                if (e.vec)
                {
                    std::printf("  got      "); for (int k = 15; k >= 0; k--) std::printf("%02X", V(ctx, rd).u8[k]); std::printf("\n");
                    std::printf("  expected "); for (int k = 15; k >= 0; k--) std::printf("%02X", e.v.u8[k]); std::printf("\n");
                    if (e.cr6) std::printf("  cr6 lt/eq got %d/%d expected %d/%d\n", ctx.cr6.lt, ctx.cr6.eq, e.all, e.none);
                }
                else std::printf("  got %016llX expected %016llX\n", (unsigned long long)R(ctx, rd).u64, (unsigned long long)e.r);
            }
        }
        if (!hasRef) { runOnly++; std::printf("ran  %-10s (no reference, checked only that it runs)\n", t.name); }
        else if (failures) failed++;
        else { passed++; std::printf("ok   %-10s\n", t.name); }
    }
    std::printf("\n%d passed, %d failed, %d run without a reference\n", passed, failed, runOnly);
    return failed ? 1 : 0;
}
