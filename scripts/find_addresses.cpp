// Finds the register save/restore helper addresses that XenonRecomp needs, straight from default.xex.
// Uses XenonRecomp's own XEX loader, so it handles compressed and encrypted executables.
// Usage: find_addresses private/default.xex
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#include <image.h>

struct Pattern { const char* key; std::vector<uint8_t> bytes; };

int main(int argc, char** argv)
{
    if (argc != 2) { std::fprintf(stderr, "usage: %s default.xex\n", argv[0]); return 1; }
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});

    Image image = Image::ParseImage(file.data(), file.size());
    if (!image.data) { std::fprintf(stderr, "could not load the image\n"); return 1; }

    const Pattern patterns[] = {
        { "restgprlr_14_address", { 0xe9,0xc1,0xff,0x68 } },
        { "savegprlr_14_address", { 0xf9,0xc1,0xff,0x68 } },
        { "restfpr_14_address",   { 0xc9,0xcc,0xff,0x70 } },
        { "savefpr_14_address",   { 0xd9,0xcc,0xff,0x70 } },
        { "restvmx_14_address",   { 0x39,0x60,0xfe,0xe0,0x7d,0xcb,0x60,0xce } },
        { "savevmx_14_address",   { 0x39,0x60,0xfe,0xe0,0x7d,0xcb,0x61,0xce } },
        { "restvmx_64_address",   { 0x39,0x60,0xfc,0x00,0x10,0x0b,0x60,0xcb } },
        { "savevmx_64_address",   { 0x39,0x60,0xfc,0x00,0x10,0x0b,0x61,0xcb } },
    };

    std::printf("# image base 0x%08zX, entry point 0x%08zX\n", image.base, image.entry_point);
    for (const auto& s : image.sections)
        std::printf("# section %-8s 0x%08zX size 0x%08X%s\n", s.name.c_str(), s.base, s.size,
                    (s.flags & SectionFlags_Code) ? " (code)" : "");

    for (const auto& p : patterns)
    {
        std::vector<size_t> hits;
        for (const auto& s : image.sections)
        {
            if (!(s.flags & SectionFlags_Code)) continue;
            for (uint32_t i = 0; i + p.bytes.size() <= s.size; i += 4)
                if (std::memcmp(s.data + i, p.bytes.data(), p.bytes.size()) == 0)
                    hits.push_back(s.base + i);
        }
        if (hits.empty()) std::printf("# %s: not found\n", p.key);
        else
        {
            std::printf("%s = 0x%08zX", p.key, hits[0]);
            if (hits.size() > 1)
            {
                std::printf("   # %zu matches:", hits.size());
                for (size_t h : hits) std::printf(" 0x%08zX", h);
            }
            std::printf("\n");
        }
    }
    return 0;
}
