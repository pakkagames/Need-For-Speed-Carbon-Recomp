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


        // Changes values of the player's private copy of a part (see Clone); a value that isn't in the copy
        // (inherited from a shared parent, or stored outside the collection) is left alone and counted.
        struct Editor
        {
            uint32_t lo1, hi1, lo2, hi2;
            size_t done = 0, skipped = 0;
            bool mine(uint32_t p) { return (p >= lo1 && p + 4 <= hi1) || (p >= lo2 && p + 4 <= hi2); }
            bool mul(uint32_t p, float f)
            {
                if (!p) return false;
                if (!mine(p)) { ++skipped; return false; }
                setf(p, getf(p) * f);
                ++done;
                return true;
            }
            bool add(uint32_t p, float v)
            {
                if (!p) return false;
                if (!mine(p)) { ++skipped; return false; }
                setf(p, getf(p) + v);
                ++done;
                return true;
            }
        };

        char buf[96];
        std::string fmt(const char* f, double v) { std::snprintf(buf, sizeof buf, f, v); return buf; }

        // A pair (front, rear) is one attribute of two floats; asking for index 1 gives back index 0's address
        // (the player's log: ride height front and rear both at 7F00F9A0), so the rear is the float after it.
        // Only taken when it looks like the same kind of value (positive, within 4x of the front); otherwise
        // there's no separate rear (0) and the rear setting is left alone.
        uint32_t pairAt(Lookup& l, uint32_t key, int i)
        {
            uint32_t p0 = l.at(key, 0);
            if (!p0 || i == 0) return p0;
            uint32_t p1 = l.at(key, uint32_t(i));
            if (p1 && p1 != p0) return p1;
            uint32_t r = p0 + 4 * uint32_t(i);
            float f = getf(p0), b = getf(r);
            bool plausible = std::isfinite(b) && ((f > 0 && b > 0 && b < f * 4 && f < b * 4) || (f == 0 && b == 0));
            return plausible ? r : 0;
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
                // Ride height: inches added to the stock value, never below 35% of it (a negative or near-zero
                // height lifted the rear instead of lowering it). Logged so the values can be checked.
                {
                    uint32_t at1 = l.at(k.height, 1);
                    float sf = hf ? getf(hf) : 0, sr = hr ? getf(hr) : 0;
                    auto height = [&](uint32_t p, float stock, float off) {
                        if (!p || !e.mine(p)) { e.add(p, 0); return; }
                        float v = std::max(stock + off, stock * 0.35f);
                        setf(p, v);
                        ++e.done;
                    };
                    height(hf, sf, gValues[kHeightF]);
                    height(hr, sr, gValues[kHeightR]);
                    nfsc::log("tuning: ride height front %.2f -> %.2f (%08X), rear %.2f -> %.2f (%08X, %s)", sf,
                              hf ? getf(hf) : 0.0f, hf, sr, hr ? getf(hr) : 0.0f, hr,
                              !hr ? "no rear value" : at1 && at1 != hf ? "own entry" : "next to the front");
                    if (uint32_t sp = pairAt(l, k.spring, 0), spr = pairAt(l, k.spring, 1); sp)
                        nfsc::log("tuning: springs front %.1f (%08X), rear %.1f (%08X)", getf(sp), sp, spr ? getf(spr) : 0.0f, spr);
                }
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
            nfsc::log("tuning: applied the settings to the player's %s", clsName(cls));
            // Which suspension geometry values the car data has (for camber / toe settings): logged once.
            if (cls == Cls::Chassis || cls == Cls::Tires)
            {
                static bool told[2] = {};
                bool& t = told[cls == Cls::Tires];
                if (!t)
                {
                    t = true;
                    static const char* names[] = { "CAMBER", "STATIC_CAMBER", "CAMBER_ANGLE", "FRONT_CAMBER", "REAR_CAMBER", "TOE",
                        "TOE_IN", "TOE_ANGLE", "FRONT_TOE", "REAR_TOE", "CASTER", "ROLL_CENTER", "TRACK_WIDTH", "WHEEL_BASE",
                        "TIRE_OFFSETS", "STEERING", "STEER_ANGLE", "MAX_STEER", "YAW_SPEED", "GRIP_SCALE", "TRAVEL",
                        "SPRING_PROGRESSION", "SHOCK_DIGRESSION", "SHOCK_VALVING", "SHOCK_BLOWOUT", "SWAYBAR_STIFFNESS" };
                    std::string found;
                    for (const char* n : names)
                    {
                        uint32_t a = l.at(attribKey(n), 0);
                        if (!a) continue;
                        uint32_t b = l.at(attribKey(n), 1);
                        found += std::string(" ") + n + "=" + fmt("%.3f", getf(a)) + (b ? "/" + fmt("%.3f", getf(b)) : std::string());
                    }
                    nfsc::log("tuning: %s values found:%s", clsName(cls), found.empty() ? " (none of the names tried)" : found.c_str());
                }
            }
        }

        // The player's private copies of part collections: header, entry table and layout (the values the
        // part objects read). Made once per collection and refreshed from the original at each race load, so
        // the shared originals, which every other car of that model reads, are never changed.
        // Collection: +0 entry table, +4 entry count (u16), +8 reference count (u16), +12 parent, +16 key,
        // +20 class, +24 layout, +28 flags. Entries are 12 bytes.
        constexpr uint32_t kHeader = 64, kLayout = 8192;
        uint32_t load16(uint32_t a) { return __builtin_bswap16(*guest::ptr<uint16_t>(a)); }
        void store16(uint32_t a, uint16_t v) { *guest::ptr<uint16_t>(a) = __builtin_bswap16(v); }
        struct Clone { uint32_t at = 0, entries = 0; };
        std::map<uint32_t, Clone> gClones;
        uint32_t cloneLocked(uint32_t src, Editor& e)
        {
            uint32_t table = guest::load32(src), count = load16(src + 4), layout = guest::load32(src + 24);
            if (!layout || count > 4096 || (count && !table))
            {
                log("tuning: can't copy collection %08X (table %08X, %u entries, layout %08X)", src, table, count, layout);
                return 0;
            }
            Clone& c = gClones[src];
            if (!c.at || c.entries < count)
            {
                c.at = kernel::AllocateObject(kHeader + count * 12 + kLayout);
                c.entries = count;
                if (!c.at) { log("tuning: no memory for a copy of %08X", src); gClones.erase(src); return 0; }
            }
            uint32_t h = c.at, t = c.at + kHeader, l = t + ((count * 12 + 15) & ~15u);
            std::memcpy(guest::ptr<uint8_t>(h), guest::ptr<uint8_t>(src), kHeader);
            std::memcpy(guest::ptr<uint8_t>(t), guest::ptr<uint8_t>(table), count * 12);
            std::memcpy(guest::ptr<uint8_t>(l), guest::ptr<uint8_t>(layout), kLayout);
            guest::store32(h + 0, t);
            guest::store32(h + 24, l);
            store16(h + 8, 0x4000);  // never released and freed by the game's allocator
            e = Editor{ t, t + count * 12, l, l + kLayout };
            return h;
        }
        // Collections the player's car uses this race, and whether another car uses one too.
        std::set<uint32_t> gPlayerParts;
        uint32_t gCarKey = 0;  // the player's car model, from the last race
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
namespace nfsc::tuning
{
    // The player's parts this race: original collection -> private copy.
    std::map<uint32_t, uint32_t> gTuned;

    // The guest call chain of a part lookup, as return addresses, up to one frame past 82480034 (making the
    // cars that drive in a race, player first). Empty for the other loads. Not yet in free roam: the player's
    // car loads there through 825330C0 (8211D028 is the crew wingman), and handing it copies there made the
    // traffic code crash (sub_82125900 -> sub_821615A0 with a null object), so free roam stays stock for now.
    std::vector<uint32_t> carChain(uint32_t sp)
    {
        std::vector<uint32_t> chain;
        bool past = false;
        for (int i = 0; i < 16; i++)
        {
            if (sp < 0x70000000 || sp >= 0x7E000000) break;
            uint32_t next = guest::load32(sp);
            if (next <= sp || next >= 0x7E000000) break;
            uint32_t ra = guest::load32(next - 8);
            chain.push_back(ra);
            if (past) return chain;
            if (ra == 0x82480034) past = true;
            sp = next;
        }
        if (past) return chain;
        chain.clear();
        return chain;
    }
}

// FindCollection(classKey, collectionKey). A race load builds the cars through the part objects
// (sub_8249C000..E000: engine 8249D498, transmission 8249D5D8, tires 8249CD28, chassis 8249D138, brakes
// 8249D370, induction 8249D758, nos 8249D878): first all cars are loaded, then the cars that drive are made
// (called through 82480034), in more than one pass, each with the player's car first. The physics reads the
// parts looked up while making them. Every car goes through the same code, so the first lookup from each call
// chain after a load is the player's: it gets a private copy of the part with the tuning, and the same chain
// again (the other cars, the same model included) gets the shared stock part. NFSC_TUNING_LOOKUPS=1 logs it.
namespace nfsc::netplay
{
    extern std::atomic<uint32_t> gPlayerCarKey, gRemoteCarKey;
}

PPC_FUNC(sub_82192B60)
{
    uint32_t cls = ctx.r3.u32, key = ctx.r4.u32, lr = uint32_t(ctx.lr);
    // Car records (pvehicle): which car is the player's (825330C0 on the stack) or the free roam crew
    // wingman's (8211D028). With a friend connected (netplay.cpp), the wingman is loaded as the friend's car.
    const char* whose = nullptr;
    if (cls == 0x4A97EC8F && lr == 0x82114D10)
    {
        nfsc::guest::setBase(base);
        uint32_t sp = ctx.r1.u32;
        for (int i = 0; i < 24 && sp >= 0x70000000 && sp < 0x7E000000; i++)
        {
            uint32_t next = nfsc::guest::load32(sp);
            if (next <= sp || next >= 0x7E000000) break;
            uint32_t ra = nfsc::guest::load32(next - 8);
            if (ra == 0x825330C0) { whose = "player"; break; }
            if (ra == 0x8211D028) { whose = "wingman"; break; }
            sp = next;
        }
        if (whose && whose[0] == 'p') nfsc::netplay::gPlayerCarKey = key;
        uint32_t friendKey = nfsc::netplay::gRemoteCarKey.load();
        // The 8211D028 path turned out to be the cop manager's car (BB9B2938 = "copmidsize"), built ahead of
        // a chase and not drawn otherwise; the friend's car now comes from traffic (netplay.cpp). The old swap
        // stays behind NFSC_NET_COP_SWAP=1.
        static const bool copSwap = [] { const char* e = std::getenv("NFSC_NET_COP_SWAP"); return e && *e == '1'; }();
        if (copSwap && whose && whose[0] == 'w' && friendKey && friendKey != key)
        {
            PPCContext saved = ctx;
            ctx.r4.u64 = friendKey;
            __imp__sub_82192B60(ctx, base);
            if (ctx.r3.u32)
            {
                nfsc::log("netplay: the wingman's car is the friend's (record %08X instead of %08X)", friendKey, key);
                return;
            }
            nfsc::log("netplay: the friend's car record %08X isn't in this game; the wingman keeps %08X", friendKey, key);
            ctx = saved;
        }
    }
    __imp__sub_82192B60(ctx, base);
    uint32_t found = ctx.r3.u32;
    static const bool netTrace = [] { const char* e = std::getenv("NFSC_NET_TRACE"); return e && *e == '1'; }();
    static int recordsLogged = 0;
    if (netTrace && whose && found && recordsLogged++ < 20)
        nfsc::log("netplay: car record %08X -> %08X for the %s", key, found, whose);
    if (!found || !key) return;
    static const bool off = [] { const char* e = std::getenv("NFSC_TUNING_OFF"); return e && *e == '1'; }();
    if (off) return;
    using namespace nfsc;
    using namespace nfsc::tuning;
    static const bool verbose = [] { const char* e = std::getenv("NFSC_TUNING_LOOKUPS"); return e && *e == '1'; }();
    static const uint32_t engineKey = attribKey("engine");
    static const struct { uint32_t key; Cls kind; } kinds[] = {
        { engineKey, Cls::Engine }, { attribKey("induction"), Cls::Induction },
        { attribKey("transmission"), Cls::Transmission }, { attribKey("chassis"), Cls::Chassis },
        { attribKey("brakes"), Cls::Brakes }, { attribKey("tires"), Cls::Tires }, { attribKey("nos"), Cls::Nos } };
    Cls kind = Cls::None;
    for (auto& k : kinds) if (k.key == cls) kind = k.kind;
    if (kind == Cls::None) return;
    if (lr < 0x8249C000 || lr >= 0x8249E000)
    {
        // Part lookups from other code (a career load, leaving the safe house): logged, a few per burst,
        // to find where those cars are made (the tuning only goes to cars made through 8249C000..E000).
        static std::mutex otherLock;
        static auto otherLast = std::chrono::steady_clock::time_point{};
        static int burst = 0, total = 0;
        std::lock_guard ol(otherLock);
        auto t = std::chrono::steady_clock::now();
        if (t - otherLast > std::chrono::seconds(5)) burst = 0;
        otherLast = t;
        if (burst < 12 && total < 300)
        {
            burst++;
            total++;
            guest::setBase(base);
            log("tuning lookup (other path): %s key %08X -> %08X from %08X; stack %s", clsName(kind), key, found, lr,
                guest::Backtrace(ctx.r1.u32, 14).c_str());
        }
        return;
    }

    guest::setBase(base);
    std::lock_guard l(gLock);
    std::vector<uint32_t> chain = carChain(ctx.r1.u32);
    // The call chains seen since the last load, and whether the last lookup was part of a load.
    static std::set<std::vector<uint32_t>> seen;
    static bool loading = false;
    static size_t done = 0, skipped = 0;
    static int logged = 0;
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    bool quiet = now - last > std::chrono::seconds(10);
    last = now;
    if (quiet || (chain.empty() && !loading))
    {
        // A new load (after a quiet spell, or loading after making cars): start over.
        if (!gTuned.empty())
            log("tuning: tuned the player's car (%zu parts, %zu values, %zu left alone)", gTuned.size(), done, skipped);
        seen.clear();
        gTuned.clear();
        gCarKey = 0;
        done = skipped = 0;
        loadLocked();
        testValuesLocked();
    }
    bool player = false;
    if (chain.empty())
    {
        loading = true;
        if (verbose && logged++ < 600) log("tuning lookup: class %08X key %08X -> %08X (loading); stack %s", cls, key, found,
            guest::Backtrace(ctx.r1.u32, 12).c_str());
        // Career free roam has no making pass: the player's car is only loaded, through 825330C0 (also when
        // leaving the safe house). Those lookups get the tuned copy.
        uint32_t sp = ctx.r1.u32;
        for (int i = 0; i < 24 && sp >= 0x70000000 && sp < 0x7E000000 && !player; i++)
        {
            uint32_t next = guest::load32(sp);
            if (next <= sp || next >= 0x7E000000) break;
            player = guest::load32(next - 8) == 0x825330C0;
            sp = next;
        }
        if (!player) return;
    }
    else
    {
        loading = false;
        player = seen.insert(chain).second;
    }
    static int madeLogged = 0;
    if (!verbose && player && madeLogged < 60)
    {
        madeLogged++;
        log("tuning lookup (making): %s key %08X -> %08X from %08X %08X", clsName(kind), key, found,
            chain.size() > 1 ? chain[1] : 0, chain.back());
    }
    if (verbose && logged++ < 600)
        log("tuning lookup: class %08X key %08X -> %08X from %08X %08X %08X (%s%s)", cls, key, found,
            chain.size() > 1 ? chain[1] : 0, chain.size() > 2 ? chain[2] : 0, chain.back(), "making", player ? ", player" : "");
    if (!player) return;
    auto it = gTuned.find(found);
    if (it != gTuned.end()) { ctx.r3.u64 = it->second; return; }
    PPCContext saved = ctx;
    Editor e{};
    uint32_t copy = cloneLocked(found, e);
    if (!copy) { ctx = saved; return; }
    gTuned[found] = copy;
    Lookup look{ ctx, base, copy };
    if (classify(look) == kind)
    {
        applyLocked(kind, look, e);
        done += e.done;
        skipped += e.skipped;
        if (kind == Cls::Transmission && !gCarKey) gCarKey = key;
    }
    ctx = saved;
    ctx.r3.u64 = copy;
}

// NFSC_TUNING_TRAP=1: which part instances the drivetrain reads the gearing through (sub_8248B810, r3 = an
// Attrib instance: +0 collection, +4 layout).
extern "C" PPC_FUNC(__imp__sub_8248B810);
PPC_FUNC(sub_8248B810)
{
    static const bool trap = [] { const char* e = std::getenv("NFSC_TUNING_TRAP"); return e && *e == '1'; }();
    if (trap)
    {
        static std::set<uint32_t> seen;
        nfsc::guest::setBase(base);
        uint32_t inst = ctx.r3.u32, coll = nfsc::guest::load32(inst);
        std::lock_guard l(nfsc::tuning::gLock);
        if (seen.size() < 24 && seen.insert(inst).second)
            nfsc::log("tuning: drivetrain reads instance %08X (collection %08X, layout %08X, final drive %.2f) from %08X; stack %s",
                inst, coll, nfsc::guest::load32(inst + 4), nfsc::tuning::getf(nfsc::guest::load32(inst + 4) + 128),
                uint32_t(ctx.lr), nfsc::guest::Backtrace(ctx.r1.u32, 8).c_str());
    }
    __imp__sub_8248B810(ctx, base);
}
