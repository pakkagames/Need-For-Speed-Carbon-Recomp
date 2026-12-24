// NFSC_FIND_TEXT="a|b" with NFSC_FIND_TEXT_AT="s1,s2": at those run seconds, search committed guest
// memory for each string (8-bit and UTF-16BE) and log where it is, with the text around it. For finding
// the game's string tables (they are packed inside ZZDATA archives on disc).
#include "kernel/guest.h"
#include "log.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace nfsc::textscan
{
    namespace
    {
        std::vector<std::string> split(const char* s, char sep)
        {
            std::vector<std::string> out;
            if (!s) return out;
            std::stringstream ss(s);
            std::string item;
            while (std::getline(ss, item, sep)) if (!item.empty()) out.push_back(item);
            return out;
        }

        std::string context(const uint8_t* p, const uint8_t* lo, const uint8_t* hi, bool wide)
        {
            const int span = wide ? 160 : 80;
            const uint8_t* a = std::max(lo, p - span);
            const uint8_t* b = std::min(hi, p + span * 2);
            std::string s;
            for (const uint8_t* q = a; q < b; q += wide ? 2 : 1)
            {
                uint8_t c = wide ? q[1] : q[0];
                if (wide && q[0]) c = '?';
                s += (c >= 32 && c < 127) ? char(c) : (c == 0 ? '|' : '.');
            }
            return s;
        }

        void scan(const std::vector<std::string>& needles)
        {
#if defined(_WIN32)
            uint8_t* base = guest::base();
            if (!base) return;
            std::vector<std::string> wide;
            for (auto& n : needles)
            {
                std::string w;
                for (char c : n) { w += '\0'; w += c; }
                wide.push_back(w);
            }
            std::vector<int> hits(needles.size() * 2, 0);
            uint8_t* p = base;
            uint8_t* end = base + 0x100000000ull;
            MEMORY_BASIC_INFORMATION mbi;
            while (p < end && VirtualQuery(p, &mbi, sizeof mbi))
            {
                uint8_t* r = static_cast<uint8_t*>(mbi.BaseAddress);
                uint8_t* rEnd = std::min(end, r + mbi.RegionSize);
                bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect;
                if (readable)
                    for (size_t i = 0; i < needles.size() * 2; i++)
                    {
                        const std::string& n = i % 2 ? wide[i / 2] : needles[i / 2];
                        for (uint8_t* q = r; q + n.size() <= rEnd && hits[i] < 12; q++)
                        {
                            q = static_cast<uint8_t*>(std::memchr(q, n[0], rEnd - q - n.size() + 1));
                            if (!q) break;
                            if (std::memcmp(q, n.data(), n.size())) continue;
                            hits[i]++;
                            log("textscan: \"%s\"%s at %08X: %s", needles[i / 2].c_str(), i % 2 ? " (utf16)" : "",
                                uint32_t(q - base), context(q, r, rEnd, i % 2).c_str());
                        }
                    }
                p = rEnd;
            }
            for (size_t i = 0; i < needles.size(); i++)
                log("textscan: \"%s\": %d 8-bit hits, %d utf16 hits", needles[i].c_str(), hits[i * 2], hits[i * 2 + 1]);
#endif
        }
    }

    void Tick()
    {
        static const auto needles = split(std::getenv("NFSC_FIND_TEXT"), '|');
        static const auto times = split(std::getenv("NFSC_FIND_TEXT_AT"), ',');
        static const auto t0 = std::chrono::steady_clock::now();
        static size_t next = 0;
        if (needles.empty() || next >= times.size()) return;
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (t < std::atof(times[next].c_str())) return;
        next++;
        log("textscan: scanning guest memory at %.0f s", t);
        scan(needles);
    }
}
