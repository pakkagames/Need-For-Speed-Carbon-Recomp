#include "iso.h"
#include "../log.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace
{
    namespace fs = std::filesystem;
    constexpr uint64_t kSector = 2048;
    // Where the game partition starts in XGD1, XGD2 and XGD3 images, and in a bare XISO.
    constexpr uint64_t kPartitions[] = { 0xFD90000ull, 0x2080000ull, 0x18300000ull, 0 };

    std::mutex gLock;
    std::FILE* gImage = nullptr;
    uint64_t gPartition = 0;
    uint32_t gRootSector = 0, gRootSize = 0;
    bool gTried = false;

    int seek(std::FILE* f, uint64_t offset)
    {
#ifdef _WIN32
        return _fseeki64(f, int64_t(offset), SEEK_SET);
#else
        return fseeko(f, off_t(offset), SEEK_SET);
#endif
    }

    bool readAt(uint64_t offset, void* out, size_t size)
    {
        return seek(gImage, offset) == 0 && std::fread(out, 1, size, gImage) == size;
    }

    uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
    uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }

    std::string lower(std::string s)
    {
        for (auto& c : s) c = char(std::tolower(uint8_t(c)));
        return s;
    }

    // Looks a name up in one directory (a binary tree of entries); returns sector and size.
    bool findInDirectory(uint32_t dirSector, uint32_t dirSize, const std::string& name, uint32_t& sector, uint32_t& size, bool& isDir)
    {
        std::vector<uint8_t> dir(dirSize);
        if (!dirSize || !readAt(gPartition + dirSector * kSector, dir.data(), dir.size())) return false;
        std::string want = lower(name);
        // Walk every entry rather than trusting the tree order: names compare case-insensitively.
        size_t pos = 0;
        while (pos + 14 <= dir.size())
        {
            uint16_t left = le16(&dir[pos]);
            if (left == 0xFFFF)  // padding to the end of this sector
            {
                pos = (pos / kSector + 1) * kSector;
                continue;
            }
            uint8_t nameLength = dir[pos + 13];
            if (pos + 14 + nameLength > dir.size()) break;
            std::string entryName(reinterpret_cast<char*>(&dir[pos + 14]), nameLength);
            if (lower(entryName) == want)
            {
                sector = le32(&dir[pos + 4]);
                size = le32(&dir[pos + 8]);
                isDir = (dir[pos + 12] & 0x10) != 0;
                return true;
            }
            pos += (14 + nameLength + 3) & ~size_t(3);
        }
        return false;
    }
}

namespace nfsc::iso
{
    bool Open()
    {
        std::lock_guard lock(gLock);
        if (gImage) return true;
        if (gTried) return false;
        gTried = true;
        const char* path = std::getenv("NFSC_ISO");
        if (!path || !*path) return false;
        gImage = std::fopen(path, "rb");
        if (!gImage)
        {
            log("iso: can't open %s", path);
            return false;
        }
        for (uint64_t partition : kPartitions)
        {
            uint8_t header[0x24];
            if (!readAt(partition + 32 * kSector, header, sizeof(header))) continue;
            if (std::memcmp(header, "MICROSOFT*XBOX*MEDIA", 20) != 0) continue;
            gPartition = partition;
            gRootSector = le32(header + 20);
            gRootSize = le32(header + 24);
            log("iso: %s, game partition at 0x%llX", path, (unsigned long long)partition);
            return true;
        }
        log("iso: %s has no XDVDFS volume", path);
        std::fclose(gImage);
        gImage = nullptr;
        return false;
    }

    bool ExtractTo(const std::vector<std::string>& parts, const fs::path& dest)
    {
        if (parts.empty() || !Open()) return false;
        std::lock_guard lock(gLock);
        uint32_t sector = gRootSector, size = gRootSize;
        bool isDir = true;
        for (auto& part : parts)
        {
            if (!isDir || !findInDirectory(sector, size, part, sector, size, isDir)) return false;
        }
        if (isDir) return false;

        std::error_code ec;
        fs::create_directories(dest.parent_path(), ec);
        fs::path temporary = dest;
        temporary += ".part";
        std::FILE* out = std::fopen(temporary.string().c_str(), "wb");
        if (!out) return false;
        log("iso: extracting %s (%u bytes) to %s", parts.back().c_str(), size, dest.string().c_str());
        std::vector<uint8_t> buffer(8 << 20);
        uint64_t offset = gPartition + sector * kSector, left = size;
        bool ok = true;
        while (left && ok)
        {
            size_t n = size_t(std::min<uint64_t>(left, buffer.size()));
            ok = readAt(offset, buffer.data(), n) && std::fwrite(buffer.data(), 1, n, out) == n;
            offset += n;
            left -= n;
        }
        std::fclose(out);
        if (ok) fs::rename(temporary, dest, ec);
        if (!ok || ec)
        {
            fs::remove(temporary, ec);
            log("iso: extracting %s failed", parts.back().c_str());
            return false;
        }
        return true;
    }
}

namespace nfsc::iso
{
    bool Locate(const std::vector<std::string>& parts, uint64_t& offset, uint64_t& size, bool& isDir)
    {
        if (!Open()) return false;
        std::lock_guard lock(gLock);
        uint32_t sector = gRootSector, sz = gRootSize;
        isDir = true;
        for (auto& part : parts)
            if (!isDir || !findInDirectory(sector, sz, part, sector, sz, isDir)) return false;
        offset = gPartition + uint64_t(sector) * kSector;
        size = sz;
        return true;
    }
    fs::path ImagePath()
    {
        const char* path = std::getenv("NFSC_ISO");
        return path ? fs::path(path) : fs::path();
    }
}
