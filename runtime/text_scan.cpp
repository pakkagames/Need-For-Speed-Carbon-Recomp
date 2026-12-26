// Text patches: console-only wording in the game's string tables ("Please don't turn off your Xbox 360
// console") is rewritten in guest memory to fit a PC. A background thread rescans committed guest memory
// now and then (the tables are packed in ZZDATA archives and loaded at run time, so there is no file to
// edit); each string is rewritten in place, no longer than it was, and padded with NULs.
// NFSC_TEXT_PATCH=0 turns this off.
//
// NFSC_FIND_TEXT="a|b" with NFSC_FIND_TEXT_AT="s1,s2": at those run seconds, search committed guest
// memory for each string (8-bit and UTF-16BE) and log where it is, with the text around it. For finding
// the game's string tables (they are packed inside ZZDATA archives on disc).
#include "kernel/guest.h"
#include "log.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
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
            // NFSC_FIND_TEXT_SPAN: bytes of context before a hit (twice that after); default 80.
            static const int narrow = [] { const char* e = std::getenv("NFSC_FIND_TEXT_SPAN"); return e ? std::atoi(e) : 80; }();
            const int span = wide ? narrow * 2 : narrow;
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
            // NFSC_FIND_TEXT_MIN=hex: skip hits below this guest address (e.g. 0x90000000 for heap only);
            // NFSC_FIND_TEXT_MAX_HITS: hits logged per needle (default 12).
            static const uint32_t minAddr = [] { const char* e = std::getenv("NFSC_FIND_TEXT_MIN"); return e ? uint32_t(std::strtoul(e, nullptr, 16)) : 0u; }();
            static const int maxHits = [] { const char* e = std::getenv("NFSC_FIND_TEXT_MAX_HITS"); return e ? std::atoi(e) : 12; }();
            uint8_t* p = base + minAddr;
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
                        for (uint8_t* q = r; q + n.size() <= rEnd && hits[i] < maxHits; q++)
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

        struct Rule { std::string find, replace; };
        const Rule kRules[] = {
            { "Do not disconnect the controller or turn off the Xbox console while", "Do not close the game while" },
            { "Please don't turn off your Xbox 360 console while", "Please don't close the game while" },
            { "Please don't turn off your Xbox 360 console.", "Please don't close the game." },
            { "Please don't turn off your Xbox console.", "Please don't close the game." },
            // Photo mode's "Take Photo" only uploads; photos are saved with F12 or LB + Y instead.
            { "You must Sign In to send a Photo to NeedforSpeed.com.", "Offline: press F12 or LB + Y to save a photo." },
        };

#if defined(_WIN32)
        bool writable(DWORD protect)
        {
            return protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
        }
#endif

        // Rewrites the NUL-terminated string (of unit size 1 or 2, big-endian for 2) holding a match at q.
        bool rewrite(uint8_t* q, const uint8_t* lo, const uint8_t* hi, size_t unit, const Rule& rule)
        {
            auto unitAt = [&](const uint8_t* p) { return unit == 1 ? p[0] : uint16_t((p[0] << 8) | p[1]); };
            const uint8_t* start = q;
            while (start - unit >= lo && unitAt(start - unit) != 0 && q - start < 2048) start -= unit;
            uint8_t* end = q;
            while (end + unit <= hi && unitAt(end) != 0 && end - q < 4096) end += unit;
            if (end + unit > hi) return false;
            // Decode to 16-bit units, edit, encode back.
            std::u16string text;
            for (const uint8_t* p = start; p < end; p += unit) text += char16_t(unitAt(p));
            std::u16string find(rule.find.begin(), rule.find.end()), repl(rule.replace.begin(), rule.replace.end());
            size_t at = text.find(find);
            if (at == std::u16string::npos) return false;
            size_t oldLen = text.size();
            text.replace(at, find.size(), repl);
            uint8_t* p = const_cast<uint8_t*>(start);
            for (size_t i = 0; i < oldLen; i++, p += unit)
            {
                char16_t c = i < text.size() ? text[i] : 0;
                if (unit == 1) p[0] = uint8_t(c);
                else { p[0] = uint8_t(c >> 8); p[1] = uint8_t(c); }
            }
            return true;
        }

        int patchPass()
        {
#if defined(_WIN32)
            uint8_t* base = guest::base();
            if (!base) return 0;
            int patched = 0;
            uint8_t* p = base;
            uint8_t* end = base + 0x100000000ull;
            MEMORY_BASIC_INFORMATION mbi;
            while (p < end && VirtualQuery(p, &mbi, sizeof mbi))
            {
                uint8_t* r = static_cast<uint8_t*>(mbi.BaseAddress);
                uint8_t* rEnd = std::min(end, r + mbi.RegionSize);
                if (mbi.State == MEM_COMMIT && writable(mbi.Protect) && !(mbi.Protect & PAGE_GUARD))
                    for (const Rule& rule : kRules)
                        for (size_t unit = 1; unit <= 2; unit++)
                        {
                            // "Please don't turn off your Xbox": the common start of every rule's match area is
                            // found by its first 12 characters, then checked in full by rewrite().
                            // For UTF-16BE the key leaves out the first high byte (always 0), so memchr
                            // looks for a letter rather than the many zero bytes; the match starts one byte back.
                            std::string key;
                            for (char c : rule.find.substr(0, 12)) { if (unit == 2 && !key.empty()) key += '\0'; key += c; }
                            for (uint8_t* q = r; q + key.size() <= rEnd; q++)
                            {
                                q = static_cast<uint8_t*>(std::memchr(q, key[0], rEnd - q - key.size() + 1));
                                if (!q) break;
                                if (std::memcmp(q, key.data(), key.size())) continue;
                                uint8_t* at = q;
                                if (unit == 2)
                                {
                                    if (q == r || q[-1] != 0) continue;
                                    at = q - 1;
                                }
                                if (rewrite(at, r, rEnd, unit, rule)) patched++;
                            }
                        }
                p = rEnd;
            }
            return patched;
#else
            return 0;
#endif
        }

        void patchThread()
        {
            int total = 0;
            for (int pass = 0;; pass++)
            {
                auto t = std::chrono::steady_clock::now();
                int n = patchPass();
                total += n;
                if (n)
                    log("text: rewrote %d console-only strings (%d so far; pass took %.0f ms)", n, total,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
                std::this_thread::sleep_for(std::chrono::seconds(pass < 18 ? 10 : 30));
            }
        }
    }

    void Tick()
    {
        static std::once_flag patchOnce;
        std::call_once(patchOnce, [] {
            const char* e = std::getenv("NFSC_TEXT_PATCH");
            if (!(e && *e == '0') && guest::base()) std::thread(patchThread).detach();
        });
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
