// Downloadable content the player copied from their own Xbox 360.
//
// On the console a DLC package is one STFS file (magic "LIVE", "PIRS" or "CON ") in
// Content\0000000000000000\454107EC\00000002\ on the hard drive. The player puts those files (any folder
// layout) in the game folder's DLC folder (NFSC_DLC_DIR moves it). Each package for this game is unpacked
// once into the content folder for type 2 (marketplace content), with an XCONTENT_DATA header beside it,
// so XamContentCreateEnumerator lists it and XamContentCreateEx mounts it like any other package.
//
// STFS layout (as in Velocity and Xenia): big-endian header; content type at 0x344, title id at 0x360,
// display name (UTF-16BE) at 0x411, header size at 0x340, volume descriptor at 0x379. Data blocks are
// 0x1000 bytes and start at the header size rounded up to 0x1000, with hash tables between them: one
// level-0 table per 0xAA blocks, one level-1 table per 0x70E4. Read-only packages (block separation bit 0
// set, the usual case for downloads) keep one copy of each table; others keep two.
#include "dlc.h"
#include "files.h"
#include "../log.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace nfsc::dlc
{
    namespace
    {
        constexpr uint32_t kTitleId = 0x454107EC;
        constexpr uint32_t kMarketplace = 0x00000002;
        constexpr uint32_t kContentDataSize = 0x134;
        constexpr uint32_t kBlock = 0x1000;

        uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
        uint32_t be24(const uint8_t* p) { return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2]; }
        uint32_t le24(const uint8_t* p) { return uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }
        uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

        class Stfs
        {
        public:
            explicit Stfs(std::vector<uint8_t> bytes) : data_(std::move(bytes))
            {
                uint32_t headerSize = be32(&data_[0x340]);
                firstTable_ = (uint64_t(headerSize) + 0xFFF) & ~uint64_t(0xFFF);
                const uint8_t* vd = &data_[0x379];
                sex_ = (~vd[2]) & 1;  // 0: read-only (one table per level), 1: two
                fileTableBlocks_ = uint16_t(vd[3] | vd[4] << 8);
                fileTableBlock_ = le24(&vd[5]);
                step0_ = sex_ ? 0xAC : 0xAB;
            }

            struct Entry { std::string name; bool dir, consecutive; uint32_t blocks, start, size; uint16_t parent; };

            bool ReadFileTable(std::vector<Entry>& out)
            {
                uint32_t block = fileTableBlock_;
                for (uint32_t b = 0; b < fileTableBlocks_; b++)
                {
                    const uint8_t* p = blockPtr(block);
                    if (!p) return false;
                    for (int i = 0; i < 64; i++)
                    {
                        const uint8_t* e = p + i * 0x40;
                        int len = e[0x28] & 0x3F;
                        if (len == 0) return true;
                        Entry entry;
                        entry.name.assign(reinterpret_cast<const char*>(e), std::min(len, 0x28));
                        entry.consecutive = (e[0x28] & 0x40) != 0;
                        entry.dir = (e[0x28] & 0x80) != 0;
                        entry.blocks = le24(e + 0x29);
                        entry.start = le24(e + 0x2F);
                        entry.parent = be16(e + 0x32);
                        entry.size = be32(e + 0x34);
                        out.push_back(entry);
                    }
                    block = nextBlock(block);
                }
                return true;
            }

            bool ReadFile(const Entry& e, std::vector<uint8_t>& out)
            {
                out.clear();
                out.reserve(e.size);
                uint32_t block = e.start;
                for (uint32_t i = 0; i < e.blocks && out.size() < e.size; i++)
                {
                    const uint8_t* p = blockPtr(block);
                    if (!p) return false;
                    size_t n = std::min<size_t>(kBlock, e.size - out.size());
                    out.insert(out.end(), p, p + n);
                    block = e.consecutive ? block + 1 : nextBlock(block);
                }
                return out.size() == e.size;
            }

        private:
            std::vector<uint8_t> data_;
            uint64_t firstTable_ = 0;
            uint32_t sex_ = 0, fileTableBlock_ = 0, step0_ = 0xAB;
            uint16_t fileTableBlocks_ = 0;

            // The block's place in the file once the hash tables before it are counted.
            uint64_t backing(uint32_t block) const
            {
                uint64_t n = (uint64_t((block + 0xAA) / 0xAA) << sex_) + block;
                if (block < 0xAA) return n;
                if (block < 0x70E4) return n + (uint64_t((block + 0x70E4) / 0x70E4) << sex_);
                return (uint64_t(1) << sex_) + n + (uint64_t((block + 0x70E4) / 0x70E4) << sex_);
            }

            const uint8_t* blockPtr(uint32_t block) const
            {
                uint64_t off = (backing(block) << 12) + firstTable_;
                return off + kBlock <= data_.size() ? &data_[off] : nullptr;
            }

            // The level-0 hash table that covers a block, and the block's 0x18-byte entry in it (SHA-1, status,
            // next block). With two tables per level the active one is picked by the level-0 entry's place
            // in the level-1 table; download packages are read-only, so this only reads the first.
            uint32_t nextBlock(uint32_t block) const
            {
                uint64_t table;
                if (block < 0xAA) table = 0;
                else
                {
                    table = uint64_t(block / 0xAA) * step0_;
                    table += uint64_t(block / 0x70E4 + 1) << sex_;
                    if (block / 0x70E4 != 0) table += uint64_t(1) << sex_;
                }
                uint64_t off = (table << 12) + firstTable_ + uint64_t(block % 0xAA) * 0x18;
                if (off + 0x18 > data_.size()) return 0xFFFFFF;
                return be24(&data_[off + 0x15]);
            }
        };

        bool readWhole(const fs::path& p, std::vector<uint8_t>& out)
        {
            std::ifstream f(p, std::ios::binary);
            if (!f) return false;
            out.assign(std::istreambuf_iterator<char>(f), {});
            return true;
        }

        std::string safeName(const std::string& name)
        {
            std::string out;
            for (char c : name)
                out += (std::isalnum(uint8_t(c)) || c == '.' || c == '_' || c == '-') ? c : '_';
            return out.empty() ? "unnamed" : out;
        }

        std::string displayName(const std::vector<uint8_t>& d)
        {
            std::string s;
            for (size_t i = 0x411; i + 1 < 0x411 + 0x80 && i + 1 < d.size(); i += 2)
            {
                uint16_t c = be16(&d[i]);
                if (!c) break;
                s += c < 0x80 ? char(c) : '?';
            }
            return s;
        }

        // Unpacks one package into dest. Returns the number of files, or -1 on a damaged package.
        int unpack(Stfs& stfs, const fs::path& dest)
        {
            std::vector<Stfs::Entry> entries;
            if (!stfs.ReadFileTable(entries)) return -1;
            std::error_code ec;
            fs::create_directories(dest, ec);
            std::map<uint16_t, fs::path> dirs;  // by file-table index
            int files = 0;
            for (size_t i = 0; i < entries.size(); i++)
            {
                const auto& e = entries[i];
                fs::path parent = e.parent == 0xFFFF ? dest : dirs.count(e.parent) ? dirs[e.parent] : fs::path();
                if (parent.empty()) return -1;
                fs::path path = parent / safeName(e.name);
                if (e.dir)
                {
                    fs::create_directories(path, ec);
                    dirs[uint16_t(i)] = path;
                    continue;
                }
                std::vector<uint8_t> bytes;
                if (!stfs.ReadFile(e, bytes)) return -1;
                std::ofstream f(path, std::ios::binary);
                f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
                if (!f) return -1;
                files++;
            }
            return files;
        }
    }

    fs::path Folder()
    {
        const char* e = std::getenv("NFSC_DLC_DIR");
        if (e && *e) return e;
        return files::DataDir().parent_path() / "DLC";
    }

    // The Xbox Live licence bits of the player's own packages for this game: the licence entries in each
    // package's header (16 entries of licensee id u64, bits u32, flags u32 at 0x22C), OR'd together. No
    // packages: 0, as on a console with nothing bought. Packages whose entries hold no bits count as all bits
    // (a package the player has is one they bought). Worked out once.
    uint32_t LicenseMask()
    {
        static const uint32_t mask = [] {
            uint32_t bits = 0;
            int packages = 0;
            fs::path source = Folder();
            std::error_code ec;
            if (fs::is_directory(source, ec))
                for (auto it = fs::recursive_directory_iterator(source, ec); it != fs::recursive_directory_iterator(); it.increment(ec))
                {
                    if (ec) break;
                    if (!it->is_regular_file(ec) || it->file_size(ec) < 0x2000) continue;
                    uint8_t h[0x364] = {};
                    {
                        std::ifstream f(it->path(), std::ios::binary);
                        f.read(reinterpret_cast<char*>(h), sizeof h);
                        if (f.gcount() < std::streamsize(sizeof h)) continue;
                    }
                    if (std::memcmp(h, "LIVE", 4) && std::memcmp(h, "PIRS", 4) && std::memcmp(h, "CON ", 4)) continue;
                    if (be32(&h[0x360]) != kTitleId || be32(&h[0x344]) != kMarketplace) continue;
                    packages++;
                    uint32_t own = 0;
                    for (int i = 0; i < 16; i++)
                    {
                        const uint8_t* e = h + 0x22C + i * 16;
                        bool anyId = false;
                        for (int b = 0; b < 8; b++) anyId |= e[b] != 0;
                        if (anyId) own |= be32(e + 8);
                    }
                    bits |= own ? own : 0xFFFFFFFFu;
                }
            log("dlc: %d package(s) of your own; licence mask %08X", packages, bits);
            return bits;
        }();
        return mask;
    }

    void Import(const fs::path& marketplaceFolder)
    {
        fs::path source = Folder();
        std::error_code ec;
        if (!fs::is_directory(source, ec)) return;
        int found = 0, added = 0;
        for (auto it = fs::recursive_directory_iterator(source, ec); it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            if (ec) break;
            if (!it->is_regular_file(ec) || it->file_size(ec) < 0x2000 || it->file_size(ec) > (1ull << 30)) continue;
            char magic[4] = {};
            {
                std::ifstream f(it->path(), std::ios::binary);
                f.read(magic, 4);
            }
            if (std::memcmp(magic, "LIVE", 4) && std::memcmp(magic, "PIRS", 4) && std::memcmp(magic, "CON ", 4)) continue;
            std::vector<uint8_t> d;
            if (!readWhole(it->path(), d) || d.size() < 0x1000) continue;
            std::string name = displayName(d), file = safeName(it->path().filename().string()).substr(0, 41);
            if (be32(&d[0x360]) != kTitleId)
            {
                log("dlc: %s (\"%s\") is for another game (title %08X), skipped", file.c_str(), name.c_str(), be32(&d[0x360]));
                continue;
            }
            if (be32(&d[0x344]) != kMarketplace)
            {
                log("dlc: %s (\"%s\") isn't downloadable content (type %08X), skipped", file.c_str(), name.c_str(), be32(&d[0x344]));
                continue;
            }
            found++;
            fs::path dest = marketplaceFolder / file, header = marketplaceFolder / (file + ".header");
            // Unpacked already from this very file? (size and time of the source, kept beside it)
            std::string stamp = std::to_string(d.size()) + " " +
                std::to_string(fs::last_write_time(it->path(), ec).time_since_epoch().count());
            {
                std::ifstream f(marketplaceFolder / (file + ".source"));
                std::string old;
                std::getline(f, old);
                if (old == stamp && fs::is_directory(dest, ec) && fs::exists(header, ec)) continue;
            }
            fs::remove_all(dest, ec);
            Stfs stfs(std::move(d));
            int files = unpack(stfs, dest);
            if (files < 0)
            {
                log("dlc: %s (\"%s\") looks damaged, skipped", file.c_str(), name.c_str());
                fs::remove_all(dest, ec);
                continue;
            }
            // XCONTENT_DATA: device 1 (hard drive), type 2, display name (UTF-16BE), file name.
            std::vector<uint8_t> cd(kContentDataSize, 0);
            cd[3] = 1;
            cd[7] = uint8_t(kMarketplace);
            for (size_t i = 0; i < name.size() && i < 127; i++) cd[8 + i * 2 + 1] = uint8_t(name[i]);
            std::memcpy(&cd[0x108], file.data(), file.size());
            std::ofstream(header, std::ios::binary).write(reinterpret_cast<const char*>(cd.data()), cd.size());
            std::ofstream(marketplaceFolder / (file + ".source")) << stamp << "\n";
            added++;
            log("dlc: added \"%s\" (%s, %d files)", name.c_str(), file.c_str(), files);
        }
        if (found) log("dlc: %d package(s) in %s, %d newly unpacked", found, source.string().c_str(), added);
    }
}
