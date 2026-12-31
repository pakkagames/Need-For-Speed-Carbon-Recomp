// XAM content imports: save games and other content packages, stored as folders on the host.
//
// A package lives in nfsc-data/content/<content type, 8 hex digits>/<file name>/, with its
// XCONTENT_DATA (0x134 bytes: device id, content type, display name, file name) beside it in
// <file name>.header so it can be listed again later. Opening a package (XamContentCreateEx) mounts its
// folder under the root name the game picks ("save:" and so on), so the game's ordinary file calls
// read and write real files there. Only the hard drive (device 1) exists.
#include "dlc.h"
#include "files.h"
#include "../import_stats.h"
#include "guest.h"
#include "objects.h"
#include "../log.h"

#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace nfsc::kernel { uint64_t ProfileXuid(); }

using namespace nfsc;
namespace fs = std::filesystem;

namespace
{
    constexpr uint32_t kSuccess = 0;
    constexpr uint32_t kFileNotFound = 0x2;
    constexpr uint32_t kPathNotFound = 0x3;
    constexpr uint32_t kInvalidParameter = 0x57;
    constexpr uint32_t kNoMoreFiles = 0x12;
    constexpr uint32_t kAlreadyExists = 0xB7;
    constexpr uint32_t kIoPending = 997;
    constexpr uint32_t kContentDataSize = 0x134;
    constexpr uint32_t kDeviceDataSize = 0x50;
    constexpr uint32_t kHardDrive = 1;


    // XOVERLAPPED: result at +0, length at +4, event handle at +12, extended error at +24.
    uint32_t complete(uint32_t overlapped, uint32_t result, uint32_t length = 0)
    {
        if (!overlapped) return result;
        static const bool trace = std::getenv("NFSC_NET_PROBE") != nullptr;
        static int traced = 0;
        if (trace && traced++ < 300) log("overlapped 0x%08X completed: result 0x%X, %u", overlapped, result, length);
        guest::store32(overlapped + 0, result);
        guest::store32(overlapped + 4, length);
        guest::store32(overlapped + 24, result);
        if (uint32_t event = guest::load32(overlapped + 12))
            if (auto object = kernel::ResolveHandle(event)) kernel::Signal(*object, 1);
        return kIoPending;
    }

    std::string guestString(uint32_t address, size_t max = 260)
    {
        std::string s;
        if (!address) return s;
        for (size_t i = 0; i < max; i++)
        {
            char c = *guest::ptr<char>(address + uint32_t(i));
            if (!c) break;
            s += c;
        }
        return s;
    }

    // A file name that is safe on the host: keep letters, digits and . _ -.
    std::string safeName(const std::string& name)
    {
        std::string out;
        for (char c : name)
            out += (std::isalnum(uint8_t(c)) || c == '.' || c == '_' || c == '-') ? c : '_';
        return out.empty() ? "unnamed" : out;
    }

    fs::path typeFolder(uint32_t contentType)
    {
        char hex[16];
        std::snprintf(hex, sizeof hex, "%08X", contentType);
        // NFSC_CONTENT_DIR moves the saves alone (scripted test runs use a copy of the player's saves,
        // so a test can never change the real ones).
        static const fs::path root = [] {
            const char* e = std::getenv("NFSC_CONTENT_DIR");
            return e && *e ? fs::path(e) : files::DataDir() / "content";
        }();
        return root / hex;
    }

    // DLC packages from the player's DLC folder are unpacked the first time the game looks for
    // marketplace content (type 2).
    void importDlcOnce(uint32_t type)
    {
        static std::once_flag once;
        if (type == 2) std::call_once(once, [] { dlc::Import(typeFolder(2)); });
    }

    struct Package { fs::path folder, header; std::string fileName; };

    Package packageFor(uint32_t contentData)
    {
        uint32_t type = guest::load32(contentData + 4);
        std::string name = safeName(guestString(contentData + 0x108, 42));
        fs::path dir = typeFolder(type);
        return { dir / name, dir / (name + ".header"), name };
    }

    // Open packages by root name, so XamContentClose can unmount them.
    std::mutex gLock;
    std::map<std::string, Package> gOpen;

    // Content enumerators: the XCONTENT_DATA records still to hand out.
    struct Enumerator { std::vector<std::vector<uint8_t>> items; size_t next = 0; uint32_t itemSize = kContentDataSize; uint32_t extra = 0; };
    std::map<uint32_t, Enumerator> gEnumerators;  // by handle

    uint32_t newEnumerator(Enumerator e)
    {
        uint32_t object = kernel::AllocateObject(0x20);
        kernel::InitialiseHeader(object, kernel::EventNotification, 1);
        uint32_t handle = kernel::CreateHandle(object);
        std::lock_guard lock(gLock);
        gEnumerators[handle] = std::move(e);
        return handle;
    }

    void writeDeviceData(uint32_t out)
    {
        std::memset(guest::ptr<uint8_t>(out), 0, kDeviceDataSize);
        guest::store32(out + 0, kHardDrive);
        guest::store32(out + 4, 1);                    // XCONTENTDEVICETYPE_HDD
        guest::store64(out + 8, 20ull << 30);          // total bytes
        guest::store64(out + 16, 16ull << 30);         // free bytes
        const char name[] = "Hard Drive";
        for (size_t i = 0; i < sizeof(name) - 1; i++)
            *guest::ptr<uint16_t>(out + 24 + uint32_t(i) * 2) = __builtin_bswap16(uint16_t(name[i]));
    }
}

// XamContentCreateEx(user, rootName, XCONTENT_DATA*, flags, DWORD* disposition, DWORD* licenseMask,
//                    cacheSize, contentSize (64-bit), XOVERLAPPED* (on the stack))
// flags & 0xF: 1 create new, 2 create always, 3 open existing, 4 open always, 5 truncate existing.
PPC_FUNC(__imp__XamContentCreateEx)
{
    NFSC_IMPORT_CALL(XamContentCreateEx);
    std::string root = guestString(ctx.r4.u32, 64);
    uint32_t data = ctx.r5.u32, flags = ctx.r6.u32, dispositionPtr = ctx.r7.u32, licensePtr = ctx.r8.u32;
    uint32_t overlapped = guest::load32(ctx.r1.u32 + 0x54);
    if (!data || root.empty()) { ctx.r3.u64 = complete(overlapped, kInvalidParameter); return; }

    importDlcOnce(guest::load32(data + 4));
    Package p = packageFor(data);
    std::error_code ec;
    bool exists = fs::is_directory(p.folder, ec);
    uint32_t mode = flags & 0xF, disposition = 2;  // 1 = created, 2 = opened
    uint32_t result = kSuccess;
    switch (mode)
    {
    case 1: if (exists) result = kAlreadyExists; else disposition = 1; break;
    case 2: if (exists) fs::remove_all(p.folder, ec); disposition = 1; break;
    case 3: case 5: if (!exists) result = kPathNotFound; break;
    default: if (!exists) disposition = 1; break;
    }
    log("content: %s package \"%s\" (type 0x%08X) as %s: flags 0x%X -> %s", disposition == 1 ? "create" : "open",
        p.fileName.c_str(), guest::load32(data + 4), root.c_str(), flags,
        result == kSuccess ? "ok" : result == kAlreadyExists ? "already exists" : "not found");
    if (result != kSuccess) { ctx.r3.u64 = complete(overlapped, result); return; }

    fs::create_directories(p.folder, ec);
    if (mode == 5)
        for (auto& entry : fs::directory_iterator(p.folder, ec)) fs::remove_all(entry.path(), ec);
    {
        // Keep the package's description so it can be listed later.
        std::ofstream header(p.header, std::ios::binary);
        std::vector<uint8_t> bytes(kContentDataSize);
        std::memcpy(bytes.data(), guest::ptr<uint8_t>(data), kContentDataSize);
        guest::store32(data + 0, kHardDrive);
        bytes[0] = 0; bytes[1] = 0; bytes[2] = 0; bytes[3] = uint8_t(kHardDrive);
        header.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    files::Mount(root, p.folder);
    {
        std::lock_guard lock(gLock);
        gOpen[root] = p;
    }
    if (dispositionPtr) guest::store32(dispositionPtr, disposition);
    // Downloadable content (type 2) is licensed by the player's own packages in DLC\ (none: nothing bought);
    // the game's own saves and other content as before.
    if (licensePtr) guest::store32(licensePtr, guest::load32(data + 4) == 2 ? dlc::LicenseMask() : 0xFFFFFFFF);
    ctx.r3.u64 = complete(overlapped, kSuccess);
}

// XamContentClose(rootName, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentClose)
{
    NFSC_IMPORT_CALL(XamContentClose);
    std::string root = guestString(ctx.r3.u32, 64);
    files::Unmount(root);
    {
        std::lock_guard lock(gLock);
        gOpen.erase(root);
    }
    ctx.r3.u64 = complete(ctx.r4.u32, kSuccess);
}

// XamContentFlush(rootName, XOVERLAPPED*): files are written straight through.
PPC_FUNC(__imp__XamContentFlush) { NFSC_IMPORT_CALL(XamContentFlush); ctx.r3.u64 = complete(ctx.r4.u32, kSuccess); }

// XamContentDelete(user, XCONTENT_DATA*, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentDelete)
{
    NFSC_IMPORT_CALL(XamContentDelete);
    Package p = packageFor(ctx.r4.u32);
    std::error_code ec;
    bool existed = fs::exists(p.folder, ec);
    fs::remove_all(p.folder, ec);
    fs::remove(p.header, ec);
    log("content: delete \"%s\"", p.fileName.c_str());
    ctx.r3.u64 = complete(ctx.r5.u32, existed ? kSuccess : kFileNotFound);
}

// XamContentGetCreator(user, XCONTENT_DATA*, BOOL* isCreator, XUID* creator, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentGetCreator)
{
    NFSC_IMPORT_CALL(XamContentGetCreator);
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, 1);
    if (ctx.r6.u32) guest::store64(ctx.r6.u32, nfsc::kernel::ProfileXuid());
    ctx.r3.u64 = complete(ctx.r7.u32, kSuccess);
}

// XamContentGetLicenseMask(DWORD* mask, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentGetLicenseMask)
{
    NFSC_IMPORT_CALL(XamContentGetLicenseMask);
    // What the player has bought on Xbox Live: only what their own packages in DLC\ license (0 with none).
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, dlc::LicenseMask());
    ctx.r3.u64 = complete(ctx.r4.u32, kSuccess);
}

// XamContentGetThumbnail(user, XCONTENT_DATA*, buffer, DWORD* size, XOVERLAPPED*): kept as thumbnail.png.
PPC_FUNC(__imp__XamContentGetThumbnail)
{
    NFSC_IMPORT_CALL(XamContentGetThumbnail);
    Package p = packageFor(ctx.r4.u32);
    uint32_t buffer = ctx.r5.u32, sizePtr = ctx.r6.u32;
    std::ifstream f(p.folder.string() + ".thumbnail", std::ios::binary);
    if (!f || !sizePtr) { ctx.r3.u64 = complete(ctx.r7.u32, kFileNotFound); return; }
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), {});
    uint32_t have = guest::load32(sizePtr);
    guest::store32(sizePtr, uint32_t(bytes.size()));
    if (buffer && have >= bytes.size()) std::memcpy(guest::ptr<char>(buffer), bytes.data(), bytes.size());
    ctx.r3.u64 = complete(ctx.r7.u32, kSuccess);
}

// XamContentSetThumbnail(user, XCONTENT_DATA*, buffer, size, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentSetThumbnail)
{
    NFSC_IMPORT_CALL(XamContentSetThumbnail);
    Package p = packageFor(ctx.r4.u32);
    std::error_code ec;
    fs::create_directories(p.folder.parent_path(), ec);
    std::ofstream f(p.folder.string() + ".thumbnail", std::ios::binary);
    if (ctx.r5.u32) f.write(guest::ptr<char>(ctx.r5.u32), ctx.r6.u32);
    ctx.r3.u64 = complete(ctx.r7.u32, kSuccess);
}

// XamContentGetDeviceState(device, XOVERLAPPED*)
PPC_FUNC(__imp__XamContentGetDeviceState)
{
    NFSC_IMPORT_CALL(XamContentGetDeviceState);
    uint32_t device = ctx.r3.u32;
    ctx.r3.u64 = complete(ctx.r4.u32, device == kHardDrive ? kSuccess : 0x48F);  // ERROR_DEVICE_NOT_CONNECTED
}

// XamContentGetDeviceData(device, XCONTENT_DEVICE_DATA* out)
PPC_FUNC(__imp__XamContentGetDeviceData)
{
    NFSC_IMPORT_CALL(XamContentGetDeviceData);
    if (ctx.r3.u32 != kHardDrive) { ctx.r3.u64 = 0x48F; return; }
    if (ctx.r4.u32) writeDeviceData(ctx.r4.u32);
    ctx.r3.u64 = kSuccess;
}

// XamContentGetDeviceName(device, WCHAR* name, capacity)
PPC_FUNC(__imp__XamContentGetDeviceName)
{
    NFSC_IMPORT_CALL(XamContentGetDeviceName);
    if (ctx.r3.u32 != kHardDrive) { ctx.r3.u64 = 0x48F; return; }
    const char name[] = "Hard Drive";
    uint32_t out = ctx.r4.u32, capacity = ctx.r5.u32;
    if (out && capacity)
    {
        uint32_t n = std::min<uint32_t>(capacity - 1, sizeof(name) - 1);
        for (uint32_t i = 0; i < n; i++) *guest::ptr<uint16_t>(out + i * 2) = __builtin_bswap16(uint16_t(name[i]));
        *guest::ptr<uint16_t>(out + n * 2) = 0;
    }
    ctx.r3.u64 = kSuccess;
}

// XamContentCreateEnumerator(user, device, contentType, flags, itemsPerCall, DWORD* bufferSize, HANDLE* out)
PPC_FUNC(__imp__XamContentCreateEnumerator)
{
    NFSC_IMPORT_CALL(XamContentCreateEnumerator);
    uint32_t device = ctx.r4.u32, type = ctx.r5.u32, items = ctx.r7.u32, sizePtr = ctx.r8.u32, out = ctx.r9.u32;
    Enumerator e;
    importDlcOnce(type);
    if (device == 0 || device == kHardDrive)
    {
        std::error_code ec;
        for (auto& entry : fs::directory_iterator(typeFolder(type), ec))
        {
            if (entry.path().extension() != ".header") continue;
            std::ifstream f(entry.path(), std::ios::binary);
            std::vector<uint8_t> bytes(kContentDataSize);
            if (f.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) &&
                fs::is_directory(entry.path().parent_path() / entry.path().stem(), ec))
                e.items.push_back(std::move(bytes));
        }
    }
    log("content: enumerating type 0x%08X on device %u: %zu packages", type, device, e.items.size());
    if (sizePtr) guest::store32(sizePtr, std::max<uint32_t>(items, 1) * kContentDataSize);
    uint32_t handle = newEnumerator(std::move(e));
    if (out) guest::store32(out, handle);
    ctx.r3.u64 = kSuccess;
}

// XamContentCreateDeviceEnumerator(contentType, flags, maxCount, DWORD* bufferSize, HANDLE* out)
PPC_FUNC(__imp__XamContentCreateDeviceEnumerator)
{
    NFSC_IMPORT_CALL(XamContentCreateDeviceEnumerator);
    Enumerator e;
    e.itemSize = kDeviceDataSize;
    std::vector<uint8_t> device(kDeviceDataSize);
    e.items.push_back(device);  // filled in by XamEnumerate
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, std::max<uint32_t>(ctx.r5.u32, 1) * kDeviceDataSize);
    uint32_t handle = newEnumerator(std::move(e));
    if (ctx.r7.u32) guest::store32(ctx.r7.u32, handle);
    ctx.r3.u64 = kSuccess;
}

// XamEnumerate(handle, flags, buffer, size, DWORD* itemsReturned, XOVERLAPPED*)
PPC_FUNC(__imp__XamEnumerate)
{
    NFSC_IMPORT_CALL(XamEnumerate);
    uint32_t handle = ctx.r3.u32, buffer = ctx.r5.u32, size = ctx.r6.u32, returned = ctx.r7.u32, overlapped = ctx.r8.u32;
    uint32_t count = 0;
    {
        std::lock_guard lock(gLock);
        auto it = gEnumerators.find(handle);
        if (it != gEnumerators.end())
        {
            Enumerator& e = it->second;
            while (e.next < e.items.size() && (count + 1) * e.itemSize <= size && buffer)
            {
                uint32_t out = buffer + count * e.itemSize;
                if (e.itemSize == kDeviceDataSize) writeDeviceData(out);
                else std::memcpy(guest::ptr<uint8_t>(out), e.items[e.next].data(), e.itemSize);
                e.next++;
                count++;
            }
        }
    }
    if (returned) guest::store32(returned, count);
    ctx.r3.u64 = complete(overlapped, count ? kSuccess : kNoMoreFiles, count);
}

// XamCreateEnumeratorHandle(user, app, openMessage, closeMessage, extraSize, itemCount, flags, HANDLE* out):
// an enumerator for one of XAM's apps (friends, sessions, ... on Xbox Live) with extraSize bytes the title
// fills in (XamGetPrivateEnumStructureFromHandle). There is no Xbox Live, so every such list is empty.
PPC_FUNC(__imp__XamCreateEnumeratorHandle)
{
    NFSC_IMPORT_CALL(XamCreateEnumeratorHandle);
    uint32_t app = ctx.r4.u32, open = ctx.r5.u32, extraSize = ctx.r7.u32, out = ctx.r10.u32;
    Enumerator e;
    e.itemSize = 1;  // no items
    if (extraSize)
    {
        e.extra = kernel::AllocateObject(extraSize);
        std::memset(guest::ptr<uint8_t>(e.extra), 0, extraSize);
    }
    static int logged = 0;
    if (logged++ < 20)
        log("xam: enumerator for app 0x%X (messages 0x%X/0x%X, %u items, %u extra bytes): empty", app, open,
            ctx.r6.u32, ctx.r8.u32, extraSize);
    uint32_t handle = newEnumerator(std::move(e));
    if (out) guest::store32(out, handle);
    ctx.r3.u64 = kSuccess;
}

// XamGetPrivateEnumStructureFromHandle(handle, void** out)
PPC_FUNC(__imp__XamGetPrivateEnumStructureFromHandle)
{
    NFSC_IMPORT_CALL(XamGetPrivateEnumStructureFromHandle);
    uint32_t handle = ctx.r3.u32, out = ctx.r4.u32, extra = 0;
    {
        std::lock_guard lock(gLock);
        auto it = gEnumerators.find(handle);
        if (it != gEnumerators.end()) extra = it->second.extra;
    }
    if (out) guest::store32(out, extra);
    ctx.r3.u64 = extra ? kSuccess : 0x6;  // ERROR_INVALID_HANDLE
}

namespace nfsc::kernel
{
    // An enumerator handle that lists nothing (for Xbox Live lists: friends and the like).
    uint32_t CreateEmptyEnumerator()
    {
        Enumerator e;
        e.itemSize = 1;
        return newEnumerator(std::move(e));
    }
}
