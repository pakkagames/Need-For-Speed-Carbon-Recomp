#include <chrono>
#include <atomic>
#include "../import_stats.h"
// File-system imports, mapped onto host folders.
//
// Xbox paths name a device and a path on it: "game:\NFS\GLOBAL\x.bin", "d:\...", "\Device\Cdrom0\..."
// (directly, or through symbolic links the game creates with ObCreateSymbolicLink). The disc devices
// map to the extracted game folder, opened read-only. Writable devices (cache, hard drive, title
// storage) map to subfolders of a separate data folder, so the game files are never touched.
//
// Folders: the game folder is the one holding default.xex, unless NFSC_GAME_DIR says otherwise;
// the data folder is "nfsc-data" next to it, unless NFSC_DATA_DIR says otherwise.
#include "files.h"
#include "iso.h"
#include "objects.h"
#include "guest.h"
#include "gpu.h"
#include "../log.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

std::atomic<int64_t> nfsc_last_movie_read_ms{ -1000000 };

namespace fs = std::filesystem;
using namespace nfsc;
using namespace nfsc::kernel;

namespace
{
    constexpr uint32_t STATUS_PENDING = 0x00000103;
    constexpr uint32_t STATUS_NO_MORE_FILES = 0x80000006;
    constexpr uint32_t STATUS_END_OF_FILE = 0xC0000011;
    constexpr uint32_t STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
    constexpr uint32_t STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A;
    constexpr uint32_t STATUS_OBJECT_NAME_COLLISION = 0xC0000035;
    constexpr uint32_t STATUS_ACCESS_DENIED = 0xC0000022;
    constexpr uint32_t STATUS_NOT_IMPLEMENTED = 0xC0000002;
    constexpr uint32_t STATUS_INFO_LENGTH_MISMATCH = 0xC0000004;

    // CreateDisposition
    constexpr uint32_t FILE_SUPERSEDE = 0, FILE_OPEN = 1, FILE_CREATE = 2, FILE_OPEN_IF = 3,
                       FILE_OVERWRITE = 4, FILE_OVERWRITE_IF = 5;
    // IO_STATUS_BLOCK.Information for creates
    constexpr uint32_t FILE_OPENED = 1, FILE_CREATED = 2, FILE_OVERWRITTEN = 3;
    // CreateOptions
    constexpr uint32_t FILE_DIRECTORY_FILE = 0x1, FILE_NON_DIRECTORY_FILE = 0x40;
    // Attributes
    constexpr uint32_t FILE_ATTRIBUTE_READONLY = 0x1, FILE_ATTRIBUTE_DIRECTORY = 0x10, FILE_ATTRIBUTE_NORMAL = 0x80;

    struct OpenFile
    {
        bool iso = false;            // read in place from the disc image: base/isoSize say where
        uint64_t base = 0, isoSize = 0;
        fs::path hostPath;
        std::string guestPath;
        std::FILE* file = nullptr;
        bool directory = false;
        bool writable = false;
        uint64_t position = 0;
        std::vector<fs::directory_entry> entries;  // for NtQueryDirectoryFile
        size_t nextEntry = 0;
        bool listed = false;
    };

    std::mutex gLock;
    std::unordered_map<uint32_t, OpenFile> gFiles;            // file object address -> file
    std::unordered_map<std::string, std::string> gLinks;      // lower-case link name -> target

    fs::path gGameDir, gDataDir;
    // Devices mounted at run time (content packages such as saves): lower-case "name:" -> host folder.
    std::mutex gMountLock;
    std::map<std::string, fs::path> gMounts;

    std::string lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    void store16(uint32_t a, uint16_t v) { *guest::ptr<uint16_t>(a) = __builtin_bswap16(v); }
    uint16_t load16(uint32_t a) { return __builtin_bswap16(*guest::ptr<uint16_t>(a)); }

    // ANSI_STRING*: u16 Length, u16 MaximumLength, char* Buffer.
    std::string readAnsiString(uint32_t address)
    {
        if (!address) return {};
        uint16_t length = load16(address);
        uint32_t buffer = guest::load32(address + 4);
        if (!buffer) return {};
        return std::string(reinterpret_cast<const char*>(guest::base() + buffer), length);
    }

    // OBJECT_ATTRIBUTES*: +0 RootDirectory handle, +4 ObjectName (ANSI_STRING*), +8 Attributes.
    struct ObjectName { uint32_t root; std::string name; };
    ObjectName readObjectAttributes(uint32_t address)
    {
        return { guest::load32(address + 0), readAnsiString(guest::load32(address + 4)) };
    }

    void setIoStatus(uint32_t iosb, uint32_t status, uint32_t information)
    {
        if (!iosb) return;
        guest::store32(iosb + 0, status);
        guest::store32(iosb + 4, information);
    }

    // NT times are 100 ns since 1601; good enough to report the host file's modification time.
    uint64_t toNtTime(fs::file_time_type t)
    {
        using namespace std::chrono;
        auto sys = time_point_cast<nanoseconds>(t - fs::file_time_type::clock::now() + system_clock::now());
        return 116444736000000000ull + uint64_t(sys.time_since_epoch().count() / 100);
    }

    // Finds a path case-insensitively, one component at a time (the console's file system is
    // case-insensitive; Windows hosts are too, but this keeps Linux and macOS builds working).
    fs::path findCaseInsensitive(const fs::path& root, const std::vector<std::string>& parts, bool& found)
    {
        fs::path current = root;
        found = true;
        for (size_t i = 0; i < parts.size(); i++)
        {
            fs::path exact = current / parts[i];
            std::error_code ec;
            if (fs::exists(exact, ec)) { current = exact; continue; }
            bool matched = false;
            if (fs::is_directory(current, ec))
            {
                std::string want = lower(parts[i]);
                for (auto& e : fs::directory_iterator(current, ec))
                {
                    if (lower(e.path().filename().string()) == want) { current = e.path(); matched = true; break; }
                }
            }
            if (!matched)
            {
                found = false;
                for (size_t j = i; j < parts.size(); j++) current /= parts[j];
                return current;
            }
        }
        return current;
    }

    // iso: the file is read in place from the disc image (host = the image, isoOffset/isoSize where it is).
    struct Resolved { fs::path host; bool writable; bool ok; bool iso = false; bool isoDir = false; uint64_t isoOffset = 0, isoSize = 0; };

    // Turns a guest path into a host path.
    Resolved resolvePath(std::string path)
    {
        std::replace(path.begin(), path.end(), '/', '\\');

        // Follow symbolic links, longest match first ("\??\game:" -> "\Device\Cdrom0").
        for (int depth = 0; depth < 8; depth++)
        {
            std::string l = lower(path);
            std::string best;
            for (auto& [link, target] : gLinks)
                if (l.rfind(link, 0) == 0 && (l.size() == link.size() || l[link.size()] == '\\') && link.size() > best.size())
                    best = link;
            if (best.empty()) break;
            path = gLinks[best] + path.substr(best.size());
        }

        std::string l = lower(path);
        if (l.rfind("\\??\\", 0) == 0) { path = path.substr(4); l = l.substr(4); }

        struct Device { const char* prefix; const char* dataFolder; };  // dataFolder null = game folder
        static const Device kDevices[] = {
            { "\\device\\cdrom0", nullptr }, { "game:", nullptr }, { "d:", nullptr }, { "dvd:", nullptr },
            { "\\device\\harddisk0\\partition1", "hdd" }, { "hdd:", "hdd" }, { "e:", "hdd" },
            { "\\device\\harddisk0\\cache0", "cache" }, { "\\device\\harddisk0\\cache1", "cache" },
            { "cache:", "cache" }, { "z:", "cache" }, { "update:", "update" }, { "title:", "title" },
            { "user:", "user" }, { "save:", "save" },
        };
        {
            std::lock_guard lock(gMountLock);
            for (auto& [prefix, folder] : gMounts)
                if (l.rfind(prefix, 0) == 0 && (l.size() == prefix.size() || l[prefix.size()] == '\\'))
                {
                    std::string rest = path.substr(prefix.size());
                    std::vector<std::string> parts;
                    size_t start = 0;
                    while (start <= rest.size())
                    {
                        size_t end = rest.find('\\', start);
                        if (end == std::string::npos) end = rest.size();
                        std::string part = rest.substr(start, end - start);
                        if (part == "..") { if (!parts.empty()) parts.pop_back(); }
                        else if (!part.empty() && part != ".") parts.push_back(part);
                        start = end + 1;
                    }
                    bool found;
                    return { findCaseInsensitive(folder, parts, found), true, true };
                }
        }
        const Device* device = nullptr;
        for (auto& d : kDevices)
        {
            size_t n = std::strlen(d.prefix);
            if (l.rfind(d.prefix, 0) == 0 && (l.size() == n || l[n] == '\\')) { device = &d; path = path.substr(n); break; }
        }
        if (!device)
        {
            // A bare relative path is relative to the game folder.
            if (!path.empty() && path[0] != '\\' && path.find(':') == std::string::npos)
                device = &kDevices[1];
            else
                return { {}, false, false };
        }

        std::vector<std::string> parts;
        size_t start = 0;
        while (start <= path.size())
        {
            size_t end = path.find('\\', start);
            if (end == std::string::npos) end = path.size();
            std::string part = path.substr(start, end - start);
            if (part == "..") { if (!parts.empty()) parts.pop_back(); }
            else if (!part.empty() && part != ".") parts.push_back(part);
            start = end + 1;
        }

        fs::path root = device->dataFolder ? gDataDir / device->dataFolder : gGameDir;
        if (device->dataFolder)
        {
            std::error_code ec;
            fs::create_directories(root, ec);
        }
        bool found;
        fs::path host = findCaseInsensitive(root, parts, found);
        if (!device->dataFolder)
        {
            // Files the extracted game folder lacks, or has empty, come from the disc image.
            std::error_code ec;
            bool empty = found && fs::is_regular_file(host, ec) && fs::file_size(host, ec) == 0;
            if (!found || empty)
            {
                // Read in place from the image (no copy; the game opens its 4 GB of ZZDATA files at boot).
                Resolved r{ iso::ImagePath(), false, true };
                if (iso::Locate(parts, r.isoOffset, r.isoSize, r.isoDir))
                {
                    r.iso = true;
                    return r;
                }
            }
        }
        return { host, device->dataFolder != nullptr, true };
    }

    // Names relative to an open directory handle.
    std::string withRoot(uint32_t rootHandle, const std::string& name)
    {
        if (!rootHandle) return name;
        auto object = ResolveHandle(rootHandle);
        if (!object) return name;
        std::lock_guard lock(gLock);
        auto it = gFiles.find(*object);
        if (it == gFiles.end()) return name;
        return it->second.guestPath + "\\" + name;
    }

    // Shared by NtCreateFile and NtOpenFile.
    uint32_t openFile(uint32_t handlePtr, uint32_t access, uint32_t attributes, uint32_t iosb,
                      uint32_t disposition, uint32_t options)
    {
        auto [root, name] = readObjectAttributes(attributes);
        std::string guestPath = withRoot(root, name);
        Resolved r = resolvePath(guestPath);
        if (!r.ok)
        {
            log("open %s: unknown device", guestPath.c_str());
            setIoStatus(iosb, STATUS_OBJECT_PATH_NOT_FOUND, 0);
            return STATUS_OBJECT_PATH_NOT_FOUND;
        }

        std::error_code ec;
        bool exists = r.iso || fs::exists(r.host, ec);
        bool isDir = r.iso ? r.isoDir : exists && fs::is_directory(r.host, ec);
        bool wantWrite = (access & 0x40000000) || (access & 0x2) || (access & 0x4)  // GENERIC_WRITE, FILE_WRITE_DATA, FILE_APPEND_DATA
                      || disposition != FILE_OPEN;
        uint32_t information = FILE_OPENED;

        if ((options & FILE_DIRECTORY_FILE) && (disposition == FILE_CREATE || disposition == FILE_OPEN_IF) && !exists)
        {
            if (!r.writable) { setIoStatus(iosb, STATUS_ACCESS_DENIED, 0); return STATUS_ACCESS_DENIED; }
            fs::create_directories(r.host, ec);
            exists = isDir = true;
            information = FILE_CREATED;
        }

        if (!exists && (disposition == FILE_OPEN || disposition == FILE_OVERWRITE))
        {
            log("open %s: not found (%s)", guestPath.c_str(), r.host.string().c_str());
            setIoStatus(iosb, STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        if (exists && disposition == FILE_CREATE)
        {
            setIoStatus(iosb, STATUS_OBJECT_NAME_COLLISION, 0);
            return STATUS_OBJECT_NAME_COLLISION;
        }
        if ((options & FILE_NON_DIRECTORY_FILE) && isDir)
        {
            setIoStatus(iosb, STATUS_ACCESS_DENIED, 0);
            return STATUS_ACCESS_DENIED;
        }

        OpenFile f;
        f.iso = r.iso;
        f.base = r.isoOffset;
        f.isoSize = r.isoSize;
        f.hostPath = r.host;
        f.guestPath = guestPath;
        f.directory = isDir;
        if (!isDir)
        {
            if (wantWrite && !r.writable)
                wantWrite = false;  // the disc is read-only; open for reading and let writes fail
            const char* mode = "rb";
            if (wantWrite)
            {
                bool truncate = disposition == FILE_SUPERSEDE || disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF;
                if (!exists || truncate) { mode = "w+b"; information = exists ? FILE_OVERWRITTEN : FILE_CREATED; }
                else mode = "r+b";
                fs::create_directories(r.host.parent_path(), ec);
            }
            f.file = std::fopen(r.host.string().c_str(), mode);
            if (!f.file)
            {
                log("open %s: host open failed (%s)", guestPath.c_str(), r.host.string().c_str());
                setIoStatus(iosb, STATUS_ACCESS_DENIED, 0);
                return STATUS_ACCESS_DENIED;
            }
            f.writable = wantWrite;
        }

        // The file object is an always-signalled event, so waiting on a file handle returns at once.
        uint32_t object = AllocateObject(0x20);
        InitialiseHeader(object, EventNotification, 1);
        {
            std::lock_guard lock(gLock);
            gFiles[object] = std::move(f);
        }
        guest::store32(handlePtr, CreateHandle(object));
        setIoStatus(iosb, STATUS_SUCCESS, information);
        log("open %s%s", guestPath.c_str(), isDir ? " (directory)" : "");
        return STATUS_SUCCESS;
    }

    OpenFile* fileFor(uint32_t handle)
    {
        auto object = ResolveHandle(handle);
        if (!object) return nullptr;
        auto it = gFiles.find(*object);
        return it == gFiles.end() ? nullptr : &it->second;
    }

    uint64_t sizeOf(OpenFile& f)
    {
        if (f.directory) return 0;
        if (f.iso) return f.isoSize;
        std::error_code ec;
        if (f.file) std::fflush(f.file);
        auto s = fs::file_size(f.hostPath, ec);
        return ec ? 0 : s;
    }

    // FILE_NETWORK_OPEN_INFORMATION (0x38): 4 times, AllocationSize, EndOfFile, FileAttributes.
    void writeNetworkOpenInfo(uint32_t out, const fs::path& path, bool writable, int64_t isoSize = -1, bool isoDir = false)
    {
        std::error_code ec;
        bool dir = isoSize >= 0 ? isoDir : fs::is_directory(path, ec);
        uint64_t size = dir ? 0 : isoSize >= 0 ? uint64_t(isoSize) : fs::file_size(path, ec);
        uint64_t time = toNtTime(fs::last_write_time(path, ec));
        for (int i = 0; i < 4; i++) guest::store64(out + i * 8, time);
        guest::store64(out + 0x20, (size + 0xFFF) & ~0xFFFull);
        guest::store64(out + 0x28, size);
        guest::store32(out + 0x30, dir ? FILE_ATTRIBUTE_DIRECTORY : (writable ? FILE_ATTRIBUTE_NORMAL : FILE_ATTRIBUTE_READONLY));
        guest::store32(out + 0x34, 0);
    }
}

namespace nfsc::files
{
    std::filesystem::path DataDir() { return gDataDir; }
    std::filesystem::path FramesDir()
    {
        const char* e = std::getenv("NFSC_FRAMES_DIR");
        return e && *e ? std::filesystem::path(e) : std::filesystem::path();
    }
    std::filesystem::path PhotosDir()
    {
        const char* e = std::getenv("NFSC_PHOTO_DIR");
        return e && *e ? std::filesystem::path(e) : gDataDir / "photos";
    }

    void Mount(const std::string& name, const std::filesystem::path& folder)
    {
        std::string key = lower(name);
        if (key.empty() || key.back() != ':') key += ':';
        std::lock_guard lock(gMountLock);
        gMounts[key] = folder;
        log("files: mounted %s at %s", key.c_str(), folder.string().c_str());
    }

    bool Unmount(const std::string& name)
    {
        std::string key = lower(name);
        if (key.empty() || key.back() != ':') key += ':';
        std::lock_guard lock(gMountLock);
        return gMounts.erase(key) != 0;
    }

    void Initialise(const std::string& xexPath)
    {
        const char* game = std::getenv("NFSC_GAME_DIR");
        const char* data = std::getenv("NFSC_DATA_DIR");
        gGameDir = game ? fs::path(game) : fs::absolute(fs::path(xexPath)).parent_path();
        gDataDir = data ? fs::path(data) : gGameDir.parent_path() / "nfsc-data";
        log("game folder: %s", gGameDir.string().c_str());
        log("data folder: %s", gDataDir.string().c_str());
    }

    bool OnHandleClosed(uint32_t handle)
    {
        auto object = ResolveHandle(handle);
        if (!object) return false;
        std::lock_guard lock(gLock);
        auto it = gFiles.find(*object);
        if (it == gFiles.end()) return false;
        if (it->second.file) std::fclose(it->second.file);
        gFiles.erase(it);
        return true;
    }
}

// NTSTATUS NtCreateFile(HANDLE* Handle, ACCESS_MASK Access, OBJECT_ATTRIBUTES* Attributes, IO_STATUS_BLOCK* Iosb,
//                       LARGE_INTEGER* AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
//                       ULONG CreateDisposition, ULONG CreateOptions)
// The ninth argument is on the stack.
PPC_FUNC(__imp__NtCreateFile)
{
    NFSC_IMPORT_CALL(NtCreateFile);
    guest::setBase(base);
    uint32_t options = guest::load32(ctx.r1.u32 + 0x54);
    ctx.r3.u64 = openFile(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r10.u32, options);
}

// NTSTATUS NtOpenFile(HANDLE* Handle, ACCESS_MASK Access, OBJECT_ATTRIBUTES* Attributes, IO_STATUS_BLOCK* Iosb,
//                     ULONG ShareAccess, ULONG OpenOptions)
PPC_FUNC(__imp__NtOpenFile)
{
    NFSC_IMPORT_CALL(NtOpenFile);
    guest::setBase(base);
    ctx.r3.u64 = openFile(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, FILE_OPEN, ctx.r8.u32);
}

// NTSTATUS NtReadFile(HANDLE File, HANDLE Event, PIO_APC_ROUTINE Apc, void* ApcContext, IO_STATUS_BLOCK* Iosb,
//                     void* Buffer, ULONG Length, LARGE_INTEGER* ByteOffset)
// Reads complete straight away; the event (if any) is signalled before returning.
PPC_FUNC(__imp__NtReadFile)
{
    NFSC_IMPORT_CALL(NtReadFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r7.u32, buffer = ctx.r8.u32, length = ctx.r9.u32;
    uint32_t status;
    size_t got = 0;
    {
        std::lock_guard lock(gLock);
        OpenFile* f = fileFor(ctx.r3.u32);
        if (!f || !f->file)
        {
            ctx.r3.u64 = STATUS_INVALID_HANDLE;
            return;
        }
        if (ctx.r10.u32)
        {
            int64_t offset = int64_t(__builtin_bswap64(*guest::ptr<uint64_t>(ctx.r10.u32)));
            if (offset >= 0) f->position = uint64_t(offset);  // -2 means "current position"
        }
#ifdef _WIN32
        _fseeki64(f->file, int64_t(f->base + f->position), SEEK_SET);
#else
        fseeko(f->file, off_t(f->base + f->position), SEEK_SET);
#endif
        if (f->iso) length = uint32_t(std::min<uint64_t>(length, f->position < f->isoSize ? f->isoSize - f->position : 0));
        gpu::d3d12::BeforeHostWrite(buffer, length);  // ReadFile can't write pages the GPU watches
        got = length ? std::fread(base + buffer, 1, length, f->file) : 0;
        {
            // A cutscene is playing: Xenia's frame limiter paces vblanks at the movie's 30 fps meanwhile
            // (third_party/xenia-gpu/src/xenia/gpu/graphics_system.cc, NFSC_MOVIE_FPS).
            const std::string& gp = f->guestPath;
            bool movie = gp.size() > 4 && (gp.find("MOVIES") != std::string::npos || gp.find("movies") != std::string::npos) &&
                         (gp.compare(gp.size() - 4, 4, ".wmv") == 0 || gp.compare(gp.size() - 4, 4, ".WMV") == 0);
            if (movie)
                nfsc_last_movie_read_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        {
            // Every 10 s, report how much was read and from which file last.
            static uint64_t reads = 0, bytes = 0;
            static auto lastReport = std::chrono::steady_clock::now();
            reads++;
            bytes += got;
            auto now = std::chrono::steady_clock::now();
            if (now - lastReport > std::chrono::seconds(10))
            {
                log("files: %llu reads, %llu KB in the last 10 s; last %s @%llu", (unsigned long long)reads,
                    (unsigned long long)(bytes >> 10), f->guestPath.c_str(), (unsigned long long)f->position);
                reads = bytes = 0;
                lastReport = now;
            }
        }
        f->position += got;
        status = (got == 0 && length != 0) ? STATUS_END_OF_FILE : STATUS_SUCCESS;
    }
    setIoStatus(iosb, status, uint32_t(got));
    if (ctx.r4.u32)
        if (auto e = ResolveHandle(ctx.r4.u32)) Signal(*e);
    if (ctx.r5.u32)
        log("NtReadFile: APC completion routines aren't supported yet");
    ctx.r3.u64 = status;
}

// NTSTATUS NtWriteFile(same arguments as NtReadFile)
PPC_FUNC(__imp__NtWriteFile)
{
    NFSC_IMPORT_CALL(NtWriteFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r7.u32, buffer = ctx.r8.u32, length = ctx.r9.u32;
    uint32_t status;
    size_t wrote = 0;
    {
        std::lock_guard lock(gLock);
        OpenFile* f = fileFor(ctx.r3.u32);
        if (!f || !f->file) { ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
        if (!f->writable)
        {
            setIoStatus(iosb, STATUS_ACCESS_DENIED, 0);
            ctx.r3.u64 = STATUS_ACCESS_DENIED;
            return;
        }
        if (ctx.r10.u32)
        {
            int64_t offset = int64_t(__builtin_bswap64(*guest::ptr<uint64_t>(ctx.r10.u32)));
            if (offset >= 0) f->position = uint64_t(offset);
        }
#ifdef _WIN32
        _fseeki64(f->file, int64_t(f->position), SEEK_SET);
#else
        fseeko(f->file, off_t(f->position), SEEK_SET);
#endif
        wrote = std::fwrite(base + buffer, 1, length, f->file);
        f->position += wrote;
        status = STATUS_SUCCESS;
    }
    setIoStatus(iosb, status, uint32_t(wrote));
    if (ctx.r4.u32)
        if (auto e = ResolveHandle(ctx.r4.u32)) Signal(*e);
    ctx.r3.u64 = status;
}

// NTSTATUS NtQueryInformationFile(HANDLE File, IO_STATUS_BLOCK* Iosb, void* Info, ULONG Length, FILE_INFORMATION_CLASS Class)
PPC_FUNC(__imp__NtQueryInformationFile)
{
    NFSC_IMPORT_CALL(NtQueryInformationFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r4.u32, out = ctx.r5.u32, length = ctx.r6.u32, cls = ctx.r7.u32;
    std::lock_guard lock(gLock);
    OpenFile* f = fileFor(ctx.r3.u32);
    if (!f) { ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    uint64_t size = sizeOf(*f);
    uint32_t written = 0;
    switch (cls)
    {
    case 4:  // FileBasicInformation: 4 times + attributes (0x28)
    {
        std::error_code ec;
        uint64_t time = toNtTime(fs::last_write_time(f->hostPath, ec));
        for (int i = 0; i < 4; i++) guest::store64(out + i * 8, time);
        guest::store32(out + 0x20, f->directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
        written = 0x28;
        break;
    }
    case 5:  // FileStandardInformation: AllocationSize, EndOfFile, NumberOfLinks, DeletePending, Directory
        guest::store64(out + 0x00, (size + 0xFFF) & ~0xFFFull);
        guest::store64(out + 0x08, size);
        guest::store32(out + 0x10, 1);
        base[out + 0x14] = 0;
        base[out + 0x15] = f->directory ? 1 : 0;
        written = 0x18;
        break;
    case 6:  // FileInternalInformation: a unique id
        guest::store64(out, std::hash<std::string>{}(f->hostPath.string()));
        written = 8;
        break;
    case 14:  // FilePositionInformation
        guest::store64(out, f->position);
        written = 8;
        break;
    case 20:  // FileEndOfFileInformation
        guest::store64(out, size);
        written = 8;
        break;
    case 34:  // FileNetworkOpenInformation
        writeNetworkOpenInfo(out, f->hostPath, f->writable, f->iso ? int64_t(f->isoSize) : -1, f->directory);
        written = 0x38;
        break;
    default:
        log("NtQueryInformationFile: class %u not supported (%s)", cls, f->guestPath.c_str());
        setIoStatus(iosb, STATUS_NOT_IMPLEMENTED, 0);
        ctx.r3.u64 = STATUS_NOT_IMPLEMENTED;
        return;
    }
    if (written > length) { ctx.r3.u64 = STATUS_INFO_LENGTH_MISMATCH; return; }
    setIoStatus(iosb, STATUS_SUCCESS, written);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtSetInformationFile(HANDLE File, IO_STATUS_BLOCK* Iosb, void* Info, ULONG Length, FILE_INFORMATION_CLASS Class)
PPC_FUNC(__imp__NtSetInformationFile)
{
    NFSC_IMPORT_CALL(NtSetInformationFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r4.u32, in = ctx.r5.u32, cls = ctx.r7.u32;
    std::lock_guard lock(gLock);
    OpenFile* f = fileFor(ctx.r3.u32);
    if (!f) { ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    switch (cls)
    {
    case 14:  // FilePositionInformation
        f->position = __builtin_bswap64(*guest::ptr<uint64_t>(in));
        break;
    case 19:  // FileAllocationInformation
    case 20:  // FileEndOfFileInformation
        if (f->writable && f->file)
        {
            std::fflush(f->file);
            std::error_code ec;
            fs::resize_file(f->hostPath, __builtin_bswap64(*guest::ptr<uint64_t>(in)), ec);
        }
        break;
    case 4:   // FileBasicInformation (times/attributes): accepted, ignored
    case 13:  // FileDispositionInformation (delete on close): ignored for now
        break;
    default:
        log("NtSetInformationFile: class %u not supported (%s)", cls, f->guestPath.c_str());
        break;
    }
    setIoStatus(iosb, STATUS_SUCCESS, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryFullAttributesFile(OBJECT_ATTRIBUTES* Attributes, FILE_NETWORK_OPEN_INFORMATION* Info)
PPC_FUNC(__imp__NtQueryFullAttributesFile)
{
    NFSC_IMPORT_CALL(NtQueryFullAttributesFile);
    guest::setBase(base);
    auto [root, name] = readObjectAttributes(ctx.r3.u32);
    std::string guestPath = withRoot(root, name);
    Resolved r = resolvePath(guestPath);
    std::error_code ec;
    if (!r.ok || (!r.iso && !fs::exists(r.host, ec)))
    {
        ctx.r3.u64 = STATUS_OBJECT_NAME_NOT_FOUND;
        return;
    }
    writeNetworkOpenInfo(ctx.r4.u32, r.host, r.writable, r.iso ? int64_t(r.isoSize) : -1, r.isoDir);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryVolumeInformationFile(HANDLE File, IO_STATUS_BLOCK* Iosb, void* Info, ULONG Length, FS_INFORMATION_CLASS Class)
PPC_FUNC(__imp__NtQueryVolumeInformationFile)
{
    NFSC_IMPORT_CALL(NtQueryVolumeInformationFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r4.u32, out = ctx.r5.u32, cls = ctx.r7.u32;
    switch (cls)
    {
    case 1:  // FileFsVolumeInformation: CreationTime, SerialNumber, LabelLength, SupportsObjects, Label
        guest::store64(out, 0);
        guest::store32(out + 8, 0x12345678);
        guest::store32(out + 12, 0);
        base[out + 16] = 0;
        setIoStatus(iosb, STATUS_SUCCESS, 0x12);
        break;
    case 3:  // FileFsSizeInformation: TotalAllocationUnits, AvailableAllocationUnits, SectorsPerUnit, BytesPerSector
        guest::store64(out + 0, 0x100000);  // 4 GB in 4 KB units
        guest::store64(out + 8, 0x080000);  // 2 GB free
        guest::store32(out + 16, 8);
        guest::store32(out + 20, 512);
        setIoStatus(iosb, STATUS_SUCCESS, 24);
        break;
    case 5:  // FileFsAttributeInformation: Attributes, MaxComponentNameLength, NameLength, Name
        guest::store32(out + 0, 0);
        guest::store32(out + 4, 255);
        guest::store32(out + 8, 4);
        std::memcpy(base + out + 12, "FATX", 4);
        setIoStatus(iosb, STATUS_SUCCESS, 16);
        break;
    default:
        log("NtQueryVolumeInformationFile: class %u not supported", cls);
        ctx.r3.u64 = STATUS_NOT_IMPLEMENTED;
        return;
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryDirectoryFile(HANDLE Dir, HANDLE Event, PIO_APC_ROUTINE Apc, void* ApcContext, IO_STATUS_BLOCK* Iosb,
//                               FILE_DIRECTORY_INFORMATION* Info, ULONG Length, ANSI_STRING* Mask, BOOLEAN Restart)
// Returns one entry per call. FILE_DIRECTORY_INFORMATION: NextEntryOffset, FileIndex, 4 times,
// EndOfFile, AllocationSize, FileAttributes, FileNameLength, FileName[] (0x40-byte header).
PPC_FUNC(__imp__NtQueryDirectoryFile)
{
    NFSC_IMPORT_CALL(NtQueryDirectoryFile);
    guest::setBase(base);
    uint32_t iosb = ctx.r7.u32, out = ctx.r8.u32, length = ctx.r9.u32;
    std::string mask = lower(readAnsiString(ctx.r10.u32));
    bool restart = base[ctx.r1.u32 + 0x57] != 0;  // ninth argument, on the stack
    std::lock_guard lock(gLock);
    OpenFile* f = fileFor(ctx.r3.u32);
    if (!f || !f->directory) { ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }

    if (!f->listed || restart)
    {
        f->entries.clear();
        std::error_code ec;
        for (auto& e : fs::directory_iterator(f->hostPath, ec))
            f->entries.push_back(e);
        std::sort(f->entries.begin(), f->entries.end(), [](auto& a, auto& b) { return a.path() < b.path(); });
        f->nextEntry = 0;
        f->listed = true;
    }

    // Masks are usually "*" or an exact name; "*.ext" is handled too.
    auto matches = [&](const std::string& name) {
        if (mask.empty() || mask == "*" || mask == "*.*") return true;
        std::string n = lower(name);
        if (mask[0] == '*') return n.size() >= mask.size() - 1 && n.compare(n.size() - (mask.size() - 1), mask.size() - 1, mask, 1) == 0;
        return n == mask;
    };

    while (f->nextEntry < f->entries.size())
    {
        const auto& e = f->entries[f->nextEntry++];
        std::string name = e.path().filename().string();
        if (!matches(name)) continue;
        if (0x40 + name.size() > length) { ctx.r3.u64 = STATUS_INFO_LENGTH_MISMATCH; return; }
        std::error_code ec;
        bool dir = e.is_directory(ec);
        uint64_t size = dir ? 0 : e.file_size(ec);
        uint64_t time = toNtTime(e.last_write_time(ec));
        guest::store32(out + 0x00, 0);
        guest::store32(out + 0x04, uint32_t(f->nextEntry));
        for (int i = 0; i < 4; i++) guest::store64(out + 0x08 + i * 8, time);
        guest::store64(out + 0x28, size);
        guest::store64(out + 0x30, (size + 0xFFF) & ~0xFFFull);
        guest::store32(out + 0x38, dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
        guest::store32(out + 0x3C, uint32_t(name.size()));
        std::memcpy(base + out + 0x40, name.data(), name.size());
        setIoStatus(iosb, STATUS_SUCCESS, uint32_t(0x40 + name.size()));
        ctx.r3.u64 = STATUS_SUCCESS;
        return;
    }
    setIoStatus(iosb, STATUS_NO_MORE_FILES, 0);
    ctx.r3.u64 = STATUS_NO_MORE_FILES;
}

PPC_FUNC(__imp__NtFlushBuffersFile)
{
    NFSC_IMPORT_CALL(NtFlushBuffersFile);
    guest::setBase(base);
    std::lock_guard lock(gLock);
    if (OpenFile* f = fileFor(ctx.r3.u32); f && f->file) std::fflush(f->file);
    setIoStatus(ctx.r4.u32, STATUS_SUCCESS, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS ObCreateSymbolicLink(ANSI_STRING* Link, ANSI_STRING* Target)
PPC_FUNC(__imp__ObCreateSymbolicLink)
{
    NFSC_IMPORT_CALL(ObCreateSymbolicLink);
    guest::setBase(base);
    std::string link = lower(readAnsiString(ctx.r3.u32));
    std::string target = readAnsiString(ctx.r4.u32);
    while (!target.empty() && target.back() == '\\') target.pop_back();
    {
        std::lock_guard lock(gLock);
        gLinks[link] = target;
    }
    log("symbolic link %s -> %s", link.c_str(), target.c_str());
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__ObDeleteSymbolicLink)
{
    NFSC_IMPORT_CALL(ObDeleteSymbolicLink);
    guest::setBase(base);
    std::string link = lower(readAnsiString(ctx.r3.u32));
    std::lock_guard lock(gLock);
    gLinks.erase(link);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// The file-system cache size: accepted and reported back.
PPC_FUNC(__imp__FscSetCacheElementCount) { NFSC_IMPORT_CALL(FscSetCacheElementCount); ctx.r3.u64 = STATUS_SUCCESS; }
PPC_FUNC(__imp__FscGetCacheElementCount) { NFSC_IMPORT_CALL(FscGetCacheElementCount); ctx.r3.u64 = 64; }
