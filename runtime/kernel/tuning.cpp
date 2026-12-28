// Dyno-style tuning for the player's car (see tuning.h).
//
// How Carbon keeps car physics: an attribute database ("Attrib") of collections, one per car part and level
// (engine, transmission, induction, nos, tires, brakes, chassis...). An Attrib::Instance (+0 collection,
// +4 layout = the collection's fixed fields) is pointed at a collection by sub_821914C8 (Instance::Change),
// and sub_8218D560(collection, key, index) returns a pointer to one attribute (keys are Bob Jenkins' lookup2
// hash of the name with 0xABCDEF00, like the game's class keys). When the game builds the cars for a race,
// sub_824883D0 points each car's instances at its parts (the call returns to 0x82488420), the player's car
// first; the physics reads the values while the car is built.
//
// So: for the first instance of each class in each burst of builds, give it a private copy of the layout
// with the tuning applied (instance+4 -> the copy). Other cars keep the shared, stock data.
#include "tuning.h"

#include "guest.h"
#include "objects.h"
#include "files.h"
#include "../log.h"

#include <ppc_context.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include <thread>

extern "C" PPC_FUNC(__imp__sub_821914C8);
extern "C" PPC_FUNC(__imp__sub_8218D560);
extern "C" PPC_FUNC(__imp__sub_82192B60);  // FindCollection(classKey, collectionKey)

namespace nfsc::tuning
{
    namespace
    {
        uint32_t attribKey(const char* s)
        {
            auto mix = [](uint32_t& a, uint32_t& b, uint32_t& c) {
                a -= b; a -= c; a ^= c >> 13; b -= c; b -= a; b ^= a << 8; c -= a; c -= b; c ^= b >> 13;
                a -= b; a -= c; a ^= c >> 12; b -= c; b -= a; b ^= a << 16; c -= a; c -= b; c ^= b >> 5;
                a -= b; a -= c; a ^= c >> 3; b -= c; b -= a; b ^= a << 10; c -= a; c -= b; c ^= b >> 15;
            };
            const uint8_t* k = reinterpret_cast<const uint8_t*>(s);
            uint32_t len = uint32_t(std::strlen(s)), n = len, a = 0x9E3779B9, b = 0x9E3779B9, c = 0xABCDEF00;
            while (n >= 12)
            {
                a += k[0] + (uint32_t(k[1]) << 8) + (uint32_t(k[2]) << 16) + (uint32_t(k[3]) << 24);
                b += k[4] + (uint32_t(k[5]) << 8) + (uint32_t(k[6]) << 16) + (uint32_t(k[7]) << 24);
                c += k[8] + (uint32_t(k[9]) << 8) + (uint32_t(k[10]) << 16) + (uint32_t(k[11]) << 24);
                mix(a, b, c);
                k += 12;
                n -= 12;
            }
            c += len;
            switch (n)
            {
            case 11: c += uint32_t(k[10]) << 24; [[fallthrough]];
            case 10: c += uint32_t(k[9]) << 16; [[fallthrough]];
            case 9: c += uint32_t(k[8]) << 8; [[fallthrough]];
            case 8: b += uint32_t(k[7]) << 24; [[fallthrough]];
            case 7: b += uint32_t(k[6]) << 16; [[fallthrough]];
            case 6: b += uint32_t(k[5]) << 8; [[fallthrough]];
            case 5: b += k[4]; [[fallthrough]];
            case 4: a += uint32_t(k[3]) << 24; [[fallthrough]];
            case 3: a += uint32_t(k[2]) << 16; [[fallthrough]];
            case 2: a += uint32_t(k[1]) << 8; [[fallthrough]];
            case 1: a += k[0];
            }
            mix(a, b, c);
            return c;
        }

        const Slider kSliders[] = {
            { "ENGINE", "POWER", "More or less torque at every RPM.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "ENGINE", "ECU LOW RPM", "Torque at low RPM: pulls harder off the line and out of slow corners.", Kind::Percent, 70, 140, 2, 100, "%" },
            { "ENGINE", "ECU MID RPM", "Torque in the middle of the rev range.", Kind::Percent, 70, 140, 2, 100, "%" },
            { "ENGINE", "ECU HIGH RPM", "Torque near the redline: more top-end pull.", Kind::Percent, 70, 140, 2, 100, "%" },
            { "ENGINE", "REV LIMIT", "Moves the redline and the rev limiter.", Kind::Offset, -1500, 1500, 100, 0, "rpm" },
            { "TURBO", "BOOST", "Turbo or supercharger boost pressure, if the car has one.", Kind::Percent, 0, 200, 5, 100, "%" },
            { "TURBO", "SPOOL SPEED", "How fast the boost builds. Higher spools quicker.", Kind::Percent, 50, 250, 10, 100, "%" },
            { "GEARBOX", "1ST GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "2ND GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "3RD GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "4TH GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "5TH GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "6TH GEAR", "Shorter (lower %) accelerates harder; longer reaches a higher speed in the gear.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "FINAL DRIVE", "All gears at once: higher % accelerates harder, lower % gives a higher top speed.", Kind::Percent, 70, 130, 1, 100, "%" },
            { "GEARBOX", "SHIFT TIME", "How long a gear change takes. Lower is quicker.", Kind::Percent, 25, 200, 5, 100, "%" },
            { "SUSPENSION", "FRONT SPRINGS", "Stiffer front springs: sharper turn-in, less grip over bumps.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "REAR SPRINGS", "Stiffer rear springs make the rear slide more easily.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "FRONT COMPRESSION", "Front dampers as the suspension compresses.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "REAR COMPRESSION", "Rear dampers as the suspension compresses.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "FRONT REBOUND", "Front dampers as the suspension extends.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "REAR REBOUND", "Rear dampers as the suspension extends.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "SUSPENSION", "FRONT ANTI-ROLL BAR", "Stiffer front bar: less body roll, more understeer.", Kind::Percent, 0, 300, 10, 100, "%" },
            { "SUSPENSION", "REAR ANTI-ROLL BAR", "Stiffer rear bar: less body roll, more oversteer.", Kind::Percent, 0, 300, 10, 100, "%" },
            { "SUSPENSION", "FRONT RIDE HEIGHT", "Lower is more stable at speed.", Kind::Offset, -3, 3, 0.25f, 0, "in" },
            { "SUSPENSION", "REAR RIDE HEIGHT", "Lower is more stable at speed.", Kind::Offset, -3, 3, 0.25f, 0, "in" },
            { "BRAKES", "FRONT BRAKES", "Front brake force.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "BRAKES", "REAR BRAKES", "Rear brake force. More rear brake helps the car rotate under braking.", Kind::Percent, 50, 200, 5, 100, "%" },
            { "BRAKES", "HANDBRAKE", "Handbrake force, for starting drifts.", Kind::Percent, 25, 300, 5, 100, "%" },
            { "TIRES", "FRONT GRIP", "Front tire grip. Less than the rear: understeer; more: oversteer.", Kind::Percent, 70, 150, 2, 100, "%" },
            { "TIRES", "REAR GRIP", "Rear tire grip. Lower it for drifting.", Kind::Percent, 70, 150, 2, 100, "%" },
            { "NITROUS", "NITROUS POWER", "How much extra power a shot of nitrous gives.", Kind::Percent, 50, 250, 5, 100, "%" },
            { "NITROUS", "NITROUS CAPACITY", "How long the nitrous lasts.", Kind::Percent, 50, 300, 10, 100, "%" },
            { "AERO", "DOWNFORCE", "More grip at speed.", Kind::Percent, 0, 300, 10, 100, "%" },
            { "AERO", "DRAG", "Less drag gives a higher top speed.", Kind::Percent, 50, 150, 5, 100, "%" },
            { "AERO", "WEIGHT BIAS", "Moves weight to the front (+) or rear (-).", Kind::Offset, -10, 10, 0.5f, 0, "%" },
        };
        constexpr int kCount = int(sizeof(kSliders) / sizeof(kSliders[0]));
        enum
        {
            kPower, kEcuLow, kEcuMid, kEcuHigh, kRevLimit, kBoost, kSpool, kGear1, kFinal = kGear1 + 6, kShift,
            kSpringF, kSpringR, kCompF, kCompR, kRebF, kRebR, kBarF, kBarR, kHeightF, kHeightR, kBrakeF, kBrakeR,
            kHandbrake, kGripF, kGripR, kNosPower, kNosCapacity, kDownforce, kDrag, kBias,
        };
        static_assert(kBias + 1 == kCount);

        std::mutex gLock;
        float gValues[kCount];
        std::string gStock[kCount];
        bool gLoaded = false;

        std::filesystem::path file() { return files::DataDir() / "tuning.ini"; }

        void loadLocked()
        {
            if (gLoaded) return;
            gLoaded = true;
            for (int i = 0; i < kCount; i++) gValues[i] = kSliders[i].def;
            std::ifstream in(file());
            std::string line;
            while (std::getline(in, line))
            {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string name = line.substr(0, eq);
                float v = float(std::atof(line.c_str() + eq + 1));
                for (int i = 0; i < kCount; i++)
                    if (name == std::string(kSliders[i].group) + "." + kSliders[i].label)
                        gValues[i] = std::clamp(v, kSliders[i].min, kSliders[i].max);
            }
        }

        // NFSC_TUNING_TEST="index=value,...": values for test runs, outside the sliders' limits too.
        void testValuesLocked()
        {
            static bool done = false;
            if (done) return;
            done = true;
            const char* e = std::getenv("NFSC_TUNING_TEST");
            if (!e) return;
            std::string s = e;
            size_t at = 0;
            while (at < s.size())
            {
                size_t end = s.find(',', at);
                if (end == std::string::npos) end = s.size();
                std::string item = s.substr(at, end - at);
                size_t eq = item.find('=');
                if (eq != std::string::npos)
                {
                    int i = std::atoi(item.c_str());
                    if (i >= 0 && i < kCount) gValues[i] = float(std::atof(item.c_str() + eq + 1));
                }
                at = end + 1;
            }
        }

        // ---- Applying ----
        struct Lookup
        {
            PPCContext& ctx;
            uint8_t* base;
            uint32_t collection;
            uint32_t at(uint32_t key, uint32_t index)
            {
                PPCContext saved = ctx;
                ctx.r3.u64 = collection;
                ctx.r4.u64 = key;
                ctx.r5.u64 = index;
                __imp__sub_8218D560(ctx, base);
                uint32_t p = ctx.r3.u32;
                ctx = saved;
                return p;
            }
        };

        float getf(uint32_t a) { uint32_t w = guest::load32(a); float f; std::memcpy(&f, &w, 4); return f; }
        void setf(uint32_t a, float f) { uint32_t w; std::memcpy(&w, &f, 4); guest::store32(a, w); }

        enum class Cls { None, Engine, Induction, Transmission, Chassis, Brakes, Tires, Nos };
        const char* clsName(Cls c)
        {
            switch (c)
            {
            case Cls::Engine: return "engine";
            case Cls::Induction: return "induction";
            case Cls::Transmission: return "transmission";
            case Cls::Chassis: return "chassis";
            case Cls::Brakes: return "brakes";
            case Cls::Tires: return "tires";
            case Cls::Nos: return "nos";
            default: return "?";
            }
        }

        struct Keys
        {
            uint32_t torque = attribKey("TORQUE"), redLine = attribKey("RED_LINE"), maxRpm = attribKey("MAX_RPM");
            uint32_t psi = attribKey("PSI"), spoolUp = attribKey("SPOOL_TIME_UP");
            uint32_t gear = attribKey("GEAR_RATIO"), final = attribKey("FINAL_GEAR"), shift = attribKey("SHIFT_SPEED");
            uint32_t spring = attribKey("SPRING_STIFFNESS"), comp = attribKey("SHOCK_STIFFNESS"),
                     reb = attribKey("SHOCK_EXT_STIFFNESS"), bar = attribKey("SWAYBAR_STIFFNESS"),
                     height = attribKey("RIDE_HEIGHT"), aero = attribKey("AERO_COEFFICIENT"),
                     drag = attribKey("DRAG_COEFFICIENT"), bias = attribKey("FRONT_WEIGHT_BIAS");
            uint32_t brakes = attribKey("BRAKES"), ebrake = attribKey("EBRAKE");
            uint32_t dyn = attribKey("DYNAMIC_GRIP"), stat = attribKey("STATIC_GRIP");
            uint32_t nosBoost = attribKey("TORQUE_BOOST"), nosCap = attribKey("NOS_CAPACITY");
        };
        const Keys& keys() { static Keys k; return k; }

        Cls classify(Lookup& l)
        {
            const Keys& k = keys();
            if (l.at(k.torque, 0)) return Cls::Engine;
            if (l.at(k.psi, 0)) return Cls::Induction;
            if (l.at(k.gear, 0)) return Cls::Transmission;
            if (l.at(k.spring, 0)) return Cls::Chassis;
            if (l.at(k.nosCap, 0)) return Cls::Nos;
            if (l.at(k.dyn, 0)) return Cls::Tires;
            if (l.at(k.brakes, 0)) return Cls::Brakes;
            return Cls::None;
        }


        // Edits values in place, keeping the originals to put back when the next race loads. (The car reads
        // the shared part data after it is built, so a private copy is not seen.)
        struct Editor
        {
            std::vector<std::pair<uint32_t, uint32_t>>& saved;
            bool mul(uint32_t p, float f)
            {
                if (!p) return false;
                saved.push_back({ p, guest::load32(p) });
                setf(p, getf(p) * f);
                return true;
            }
            bool add(uint32_t p, float v)
            {
                if (!p) return false;
                saved.push_back({ p, guest::load32(p) });
                setf(p, getf(p) + v);
                return true;
            }
        };

        char buf[96];
        std::string fmt(const char* f, double v) { std::snprintf(buf, sizeof buf, f, v); return buf; }

        // A pair (front, rear) is one attribute; index 1 may not be addressable on its own.
        uint32_t pairAt(Lookup& l, uint32_t key, int i)
        {
            uint32_t p0 = l.at(key, 0);
            if (!p0 || i == 0) return p0;
            uint32_t p1 = l.at(key, uint32_t(i));
            return p1 ? p1 : p0 + 4 * uint32_t(i);
        }

        void applyLocked(Cls cls, Lookup& l, Editor& e)
        {
            const Keys& k = keys();
            auto pct = [&](int s) { return gValues[s] / 100.0f; };
            switch (cls)
            {
            case Cls::Engine:
            {
                std::vector<uint32_t> pts;
                for (uint32_t i = 0; i < 32; i++)
                {
                    uint32_t p = l.at(k.torque, i);
                    if (!p) break;
                    pts.push_back(p);
                }
                size_t n = pts.size();
                std::string curve;
                for (size_t i = 0; i < n; i++)
                {
                    float band = i * 3 < n ? pct(kEcuLow) : i * 3 < 2 * n ? pct(kEcuMid) : pct(kEcuHigh);
                    curve += (i ? " " : "") + fmt("%.0f", getf(pts[i]));
                    e.mul(pts[i], pct(kPower) * band);
                }
                gStock[kPower] = gStock[kEcuLow] = gStock[kEcuMid] = gStock[kEcuHigh] = "Stock torque curve: " + curve;
                uint32_t red = l.at(k.redLine, 0), max = l.at(k.maxRpm, 0);
                if (red) gStock[kRevLimit] = "Stock redline: " + fmt("%.0f rpm", getf(red));
                e.add(red, gValues[kRevLimit]);
                e.add(max, gValues[kRevLimit]);
                break;
            }
            case Cls::Induction:
            {
                uint32_t psi = l.at(k.psi, 0), up = l.at(k.spoolUp, 0);
                if (psi) gStock[kBoost] = "Stock boost: " + fmt("%.1f psi", getf(psi));
                if (up) gStock[kSpool] = "Stock spool time: " + fmt("%.2f s", getf(up));
                e.mul(psi, pct(kBoost));
                if (pct(kSpool) > 0) e.mul(up, 1.0f / pct(kSpool));
                break;
            }
            case Cls::Transmission:
            {
                // GEAR_RATIO: reverse, neutral, then 1st...
                std::string ratios;
                for (int g = 0; g < 6; g++)
                {
                    uint32_t p = l.at(k.gear, uint32_t(2 + g));
                    if (!p) { gStock[kGear1 + g] = "This car has no gear " + std::to_string(g + 1) + "."; continue; }
                    gStock[kGear1 + g] = "Stock ratio: " + fmt("%.2f", getf(p));
                    e.mul(p, pct(kGear1 + g));
                }
                uint32_t fin = l.at(k.final, 0), shift = l.at(k.shift, 0);
                if (fin) gStock[kFinal] = "Stock final drive: " + fmt("%.2f", getf(fin));
                if (shift) gStock[kShift] = "Stock shift time: " + fmt("%.2f s", getf(shift));
                e.mul(fin, pct(kFinal));
                e.mul(shift, pct(kShift));
                break;
            }
            case Cls::Chassis:
            {
                struct { uint32_t key; int f, r; const char* what; } pairs[] = {
                    { k.spring, kSpringF, kSpringR, "springs" }, { k.comp, kCompF, kCompR, "compression" },
                    { k.reb, kRebF, kRebR, "rebound" }, { k.bar, kBarF, kBarR, "anti-roll bars" } };
                for (auto& pr : pairs)
                {
                    uint32_t f = pairAt(l, pr.key, 0), r = pairAt(l, pr.key, 1);
                    if (f) gStock[pr.f] = gStock[pr.r] = std::string("Stock ") + pr.what + ": " + fmt("%.0f", getf(f)) + " front, " + fmt("%.0f", getf(r)) + " rear";
                    e.mul(f, pct(pr.f));
                    e.mul(r, pct(pr.r));
                }
                uint32_t hf = pairAt(l, k.height, 0), hr = pairAt(l, k.height, 1);
                if (hf) gStock[kHeightF] = gStock[kHeightR] = "Stock ride height: " + fmt("%.1f in", getf(hf)) + " front, " + fmt("%.1f in", getf(hr)) + " rear";
                e.add(hf, gValues[kHeightF]);
                e.add(hr, gValues[kHeightR]);
                uint32_t aero = l.at(k.aero, 0), drag = l.at(k.drag, 0), bias = l.at(k.bias, 0);
                if (aero) gStock[kDownforce] = "Stock downforce: " + fmt("%.2f", getf(aero));
                if (drag) gStock[kDrag] = "Stock drag: " + fmt("%.2f", getf(drag));
                if (bias) gStock[kBias] = "Stock weight on the front: " + fmt("%.1f%%", getf(bias));
                e.mul(aero, pct(kDownforce));
                e.mul(drag, pct(kDrag));
                e.add(bias, gValues[kBias]);
                break;
            }
            case Cls::Brakes:
            {
                uint32_t f = pairAt(l, k.brakes, 0), r = pairAt(l, k.brakes, 1), hb = l.at(k.ebrake, 0);
                if (f) gStock[kBrakeF] = gStock[kBrakeR] = "Stock brakes: " + fmt("%.0f", getf(f)) + " front, " + fmt("%.0f", getf(r)) + " rear";
                if (hb) gStock[kHandbrake] = "Stock handbrake: " + fmt("%.0f", getf(hb));
                e.mul(f, pct(kBrakeF));
                e.mul(r, pct(kBrakeR));
                e.mul(hb, pct(kHandbrake));
                break;
            }
            case Cls::Tires:
            {
                uint32_t df = pairAt(l, k.dyn, 0), dr = pairAt(l, k.dyn, 1), sf = pairAt(l, k.stat, 0), sr = pairAt(l, k.stat, 1);
                if (df) gStock[kGripF] = gStock[kGripR] = "Stock grip: " + fmt("%.2f", getf(df)) + " front, " + fmt("%.2f", getf(dr)) + " rear";
                e.mul(df, pct(kGripF));
                e.mul(sf, pct(kGripF));
                e.mul(dr, pct(kGripR));
                e.mul(sr, pct(kGripR));
                break;
            }
            case Cls::Nos:
            {
                uint32_t b = l.at(k.nosBoost, 0), c = l.at(k.nosCap, 0);
                if (b) gStock[kNosPower] = "Stock nitrous boost: " + fmt("%.2f", getf(b));
                if (c) gStock[kNosCapacity] = "Stock nitrous capacity: " + fmt("%.1f", getf(c));
                e.mul(b, pct(kNosPower));
                e.mul(c, pct(kNosCapacity));
                break;
            }
            default: break;
            }
        }

        // The originals of the values changed for the player's car, back to front.
        std::vector<std::pair<uint32_t, uint32_t>> gSaved;
        void restoreLocked()
        {
            for (auto r = gSaved.rbegin(); r != gSaved.rend(); ++r) guest::store32(r->first, r->second);
            gSaved.clear();
        }
        // Collections the player's car uses this race, and whether another car uses one too.
        std::set<uint32_t> gPlayerParts;
        // NFSC_TUNING_FIND: where the player's transmission values were, and what they were (before tuning).
        uint32_t gFindFinal = 0, gFindFinalValue = 0, gFindGears[3] = {};
    }

    int Count() { return kCount; }
    const Slider& Get(int i) { return kSliders[i]; }
    float Value(int i) { std::lock_guard l(gLock); loadLocked(); return gValues[i]; }
    void SetValue(int i, float v)
    {
        std::lock_guard l(gLock);
        loadLocked();
        gValues[i] = std::clamp(std::round(v / kSliders[i].step) * kSliders[i].step, kSliders[i].min, kSliders[i].max);
    }
    void ResetAll()
    {
        std::lock_guard l(gLock);
        loadLocked();
        for (int i = 0; i < kCount; i++) gValues[i] = kSliders[i].def;
    }
    std::string ValueText(int i)
    {
        float v = Value(i);
        const Slider& s = kSliders[i];
        char b[48];
        if (s.kind == Kind::Percent) std::snprintf(b, sizeof b, "%.0f%%", v);
        else if (s.step < 1) std::snprintf(b, sizeof b, "%+.2f %s", v, s.unit);
        else std::snprintf(b, sizeof b, "%+.0f %s", v, s.unit);
        return b;
    }
    std::string StockText(int i) { std::lock_guard l(gLock); return gStock[i]; }
    bool Active()
    {
        std::lock_guard l(gLock);
        loadLocked();
        for (int i = 0; i < kCount; i++)
            if (gValues[i] != kSliders[i].def) return true;
        return false;
    }
    void Save()
    {
        std::lock_guard l(gLock);
        loadLocked();
        if (std::getenv("NFSC_TUNING_TEST")) { log("tuning: test values, not saved"); return; }
        std::error_code ec;
        std::filesystem::create_directories(files::DataDir(), ec);
        std::ofstream out(file());
        out << "; Need for Speed Carbon tuning (the F9 page). Applied to your car each time a race loads.\n";
        for (int i = 0; i < kCount; i++) out << kSliders[i].group << "." << kSliders[i].label << "=" << gValues[i] << "\n";
        log("tuning: saved to %s", file().string().c_str());
    }
}

using namespace nfsc;

// Instance::Change(instance, collection): the race-car builds (sub_824883D0 .. sub_82489278), the player's car
// first. Its parts' values are tuned in place until the next race loads.
PPC_FUNC(sub_821914C8)
{
    uint32_t instance = ctx.r3.u32, collection = ctx.r4.u32, lr = uint32_t(ctx.lr);
    // NFSC_TUNING_PROBE="name,...": look up the transmission and engine collections named after cars (as PC mods
    // name them) and log them; NFSC_TUNING_PROBE_EDIT=name triples that car's final drive (tests).
    if (const char* probe = std::getenv("NFSC_TUNING_PROBE"))
    {
        static bool done = false;
        if (!done)
        {
            done = true;
            using namespace tuning;
            guest::setBase(base);
            PPCContext saved = ctx;
            const char* edit = std::getenv("NFSC_TUNING_PROBE_EDIT");
            std::string list = probe;
            size_t at = 0;
            while (at < list.size())
            {
                size_t end = list.find(',', at);
                if (end == std::string::npos) end = list.size();
                std::string name = list.substr(at, end - at);
                at = end + 1;
                uint32_t found[2] = {};
                const uint32_t classes[2] = { attribKey("transmission"), attribKey("engine") };
                for (int c = 0; c < 2; c++)
                {
                    ctx.r3.u64 = classes[c];
                    ctx.r4.u64 = attribKey(name.c_str());
                    __imp__sub_82192B60(ctx, base);
                    found[c] = ctx.r3.u32;
                }
                ctx = saved;
                float fin = 0, torque = 0;
                uint32_t finAt = 0;
                if (found[0])
                {
                    Lookup l{ ctx, base, found[0] };
                    finAt = l.at(keys().final, 0);
                    if (finAt) fin = getf(finAt);
                }
                if (found[1])
                {
                    Lookup l{ ctx, base, found[1] };
                    uint32_t t = l.at(keys().torque, 0);
                    if (t) torque = getf(t);
                }
                log("tuning probe: %s: transmission %08X (final drive %g at %08X), engine %08X (torque[0] %g)", name.c_str(),
                    found[0], fin, finAt, found[1], torque);
                if (edit && name == edit && finAt)
                {
                    setf(finAt, fin * 3);
                    log("tuning probe: %s's final drive is now %g", name.c_str(), fin * 3);
                }
            }
            ctx = saved;
        }
    }
    // NFSC_TUNING_DUMP=1: dump the header of every collection handed to an instance (first 50), to find where a
    // collection keeps its own key and its parent's (to tell which car the player's per-race car record is).
    if (std::getenv("NFSC_TUNING_DUMP") && collection)
    {
        static int n = 0;
        static std::set<uint32_t> seen;
        guest::setBase(base);
        if (n < 60 && seen.insert(collection).second)
        {
            n++;
            std::string w;
            for (int i = 0; i < 12; i++) { char b[12]; std::snprintf(b, sizeof b, " %08X", guest::load32(collection + i * 4)); w += b; }
            log("tuning dump: collection %08X from %08X:%s", collection, lr, w.c_str());
        }
    }
    if (instance && collection && lr >= 0x824883D0 && lr < 0x82489278)
    {
        using namespace tuning;
        static std::chrono::steady_clock::time_point last;
        static std::set<Cls> taken;
        static std::map<uint32_t, Cls> classes;
        guest::setBase(base);
        std::lock_guard l(gLock);
        loadLocked();
        testValuesLocked();
        auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::seconds(3))
        {
            restoreLocked();
            taken.clear();
            gPlayerParts.clear();
        }
        last = now;
        Lookup look{ ctx, base, collection };
        auto it = classes.find(collection);
        Cls cls = it != classes.end() ? it->second : (classes[collection] = classify(look));
        if (cls != Cls::None)
        {
            // NFSC_TUNING_ALL=1 (tests): every car gets the tuning, once per part.
            static const bool all = [] { const char* e = std::getenv("NFSC_TUNING_ALL"); return e && *e == '1'; }();
            bool first = taken.insert(cls).second;
            if (all && !first && !gPlayerParts.count(collection)) first = true;
            if (first)
            {
                size_t before = gSaved.size();
                if (cls == Cls::Transmission)
                {
                    uint32_t fin = look.at(keys().final, 0);
                    gFindFinalValue = fin ? guest::load32(fin) : 0;
                }
                Editor e{ gSaved };
                applyLocked(cls, look, e);
                gPlayerParts.insert(collection);
                if (cls == Cls::Transmission)
                {
                    // For NFSC_TUNING_FIND: the stock final drive and 1st-3rd ratios, as stored (big-endian).
                    uint32_t fin = look.at(keys().final, 0);
                    gFindFinal = fin ? fin : 0;
                    for (int g = 0; g < 3; g++)
                    {
                        uint32_t p = look.at(keys().gear, uint32_t(2 + g));
                        gFindGears[g] = p ? guest::load32(p) : 0;
                    }
                }
                log("tuning: the player's %s (collection %08X): %zu values tuned", clsName(cls), collection, gSaved.size() - before);
            }
            else if (gPlayerParts.count(collection))
                log("tuning: another car shares the player's %s (collection %08X)", clsName(cls), collection);
        }
    }
    __imp__sub_821914C8(ctx, base);
}

// NFSC_POKE="hexaddr=float@seconds,...": write a float into guest memory at a time (tests).
namespace
{
    struct Poker
    {
        Poker()
        {
            const char* e = std::getenv("NFSC_POKE");
            if (!e) return;
            std::string s = e;
            std::thread([s] {
                auto start = std::chrono::steady_clock::now();
                size_t at = 0;
                while (at < s.size())
                {
                    size_t end = s.find(',', at);
                    if (end == std::string::npos) end = s.size();
                    std::string item = s.substr(at, end - at);
                    at = end + 1;
                    size_t eq = item.find('='), when = item.find('@');
                    if (eq == std::string::npos || when == std::string::npos) continue;
                    uint32_t address = uint32_t(std::strtoul(item.c_str(), nullptr, 16));
                    float value = float(std::atof(item.c_str() + eq + 1));
                    std::this_thread::sleep_until(start + std::chrono::milliseconds(int(std::atof(item.c_str() + when + 1) * 1000)));
                    uint32_t w;
                    std::memcpy(&w, &value, 4);
                    float old;
                    uint32_t ow = nfsc::guest::load32(address);
                    std::memcpy(&old, &ow, 4);
                    nfsc::guest::store32(address, w);
                    nfsc::log("poke: guest %08X: %g -> %g", address, old, value);
                }
            }).detach();
        }
    } gPoker;
}

// NFSC_TUNING_FIND=seconds: at that time, search guest memory for copies of the player's final drive and
// 1st-3rd gear ratios (to find where the drivetrain keeps them), log them, and 5 s later triple every copy
// of the final drive but the part's own (to see which one the car uses).
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
namespace
{
    struct Finder
    {
        Finder()
        {
            const char* e = std::getenv("NFSC_TUNING_FIND");
            if (!e) return;
            int at = std::atoi(e);
            std::thread([at] {
                std::this_thread::sleep_for(std::chrono::seconds(at));
                using namespace nfsc::tuning;
                uint32_t finalWord, gears[3], own;
                {
                    std::lock_guard l(gLock);
                    finalWord = gFindFinalValue;
                    own = gFindFinal;
                    std::memcpy(gears, gFindGears, sizeof gears);
                }
                nfsc::log("tuning find: final %08X (at %08X), gears %08X %08X %08X", finalWord, own, gears[0], gears[1], gears[2]);
                if (!finalWord || !gears[0]) return;
                uint32_t bf = __builtin_bswap32(finalWord), b0 = __builtin_bswap32(gears[0]), b1 = __builtin_bswap32(gears[1]),
                         b2 = __builtin_bswap32(gears[2]);
                std::vector<uint32_t> finals;
                int gearHits = 0;
                uint8_t* base = nfsc::guest::base();
                for (uint64_t a = 0x40000000; a < 0x100000000ull;)
                {
                    MEMORY_BASIC_INFORMATION mi{};
                    if (!VirtualQuery(base + a, &mi, sizeof mi)) break;
                    uint64_t start = uint64_t(reinterpret_cast<uint8_t*>(mi.BaseAddress) - base);
                    uint64_t end = start + mi.RegionSize;
                    bool readable = mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                                    (mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY));
                    if (readable)
                    {
                        const uint32_t* w = reinterpret_cast<const uint32_t*>(base + start);
                        size_t n = size_t((end - start) / 4);
                        for (size_t i = 0; i < n; i++)
                        {
                            uint32_t guestAddr = uint32_t(start + i * 4);
                            if (w[i] == bf && finals.size() < 200) finals.push_back(guestAddr);
                            if (i + 2 < n && w[i] == b0 && w[i + 1] == b1 && w[i + 2] == b2 && gearHits++ < 40)
                                nfsc::log("tuning find: gears 1-3 at %08X", guestAddr);
                        }
                    }
                    a = end > a ? end : a + 0x10000;
                }
                std::string list;
                for (uint32_t f : finals) { char b[12]; std::snprintf(b, sizeof b, " %08X", f); list += b; }
                nfsc::log("tuning find: %zu copies of the final drive:%s", finals.size(), list.c_str());
                std::this_thread::sleep_for(std::chrono::seconds(5));
                int changed = 0;
                for (uint32_t f : finals)
                {
                    if (f == own || nfsc::guest::load32(f) != finalWord) continue;
                    float v;
                    std::memcpy(&v, &finalWord, 4);
                    v *= 3;
                    uint32_t nw;
                    std::memcpy(&nw, &v, 4);
                    nfsc::guest::store32(f, nw);
                    changed++;
                }
                nfsc::log("tuning find: tripled %d copies of the final drive", changed);
            }).detach();
        }
    } gFinder;
}
#endif
