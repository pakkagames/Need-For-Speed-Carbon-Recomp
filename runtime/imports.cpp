// Resolves the game's data imports: kernel and XAM variables such as XexExecutableModuleHandle or
// KeTimeStampBundle. XenonRecomp turns function imports into calls, but it leaves each data import
// as an unresolved record in the image. On a real console the loader writes the variable's address
// into that slot, so the runtime does the same: every variable gets zeroed storage in guest memory.
//
// Zero is a safe start for most of them (for example a null module handle makes the CRT skip its
// stack-size lookup). Variables the game needs real values in get filled in by name in
// InitialiseVariable() below as the runtime grows.
#include "imports.h"
#include "log.h"

#include <image.h>
#include <xex.h>

#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// Ordinal-to-name tables from XenonUtils (xex.cpp). Names carry the "__imp__" prefix.
extern std::unordered_map<size_t, const char*> XboxKernelExports;
extern std::unordered_map<size_t, const char*> XamExports;

namespace nfsc
{
    namespace
    {
        constexpr uint32_t kVariableSlotSize = 0x100;

        void store32(uint8_t* base, uint32_t address, uint32_t value)
        {
            *reinterpret_cast<uint32_t*>(base + address) = __builtin_bswap32(value);
        }

        void InitialiseVariable(uint8_t* base, const std::string& name, uint32_t address)
        {
            (void)base; (void)address;
            // Real values go here as they're needed, for example:
            //   if (name == "XboxKrnlVersion") { ...write the 2.0.x kernel version... }
            (void)name;
        }
    }

    size_t ResolveDataImports(const uint8_t* xex, uint8_t* base, uint32_t storageAddress, uint32_t storageSize)
    {
        auto* imports = reinterpret_cast<const Xex2ImportHeader*>(getOptHeaderPtr(xex, XEX_HEADER_IMPORT_LIBRARIES));
        if (!imports)
            return 0;

        // Library names come first, padded to 4 bytes.
        std::vector<std::string> libraries;
        const char* strings = reinterpret_cast<const char*>(imports + 1);
        size_t offset = 0;
        for (uint32_t i = 0; i < imports->numImports; i++)
        {
            libraries.emplace_back(strings + offset);
            offset += ((libraries.back().size() + 1) + 3) & ~size_t(3);
        }

        auto* library = reinterpret_cast<const Xex2ImportLibrary*>(
            reinterpret_cast<const char*>(imports) + sizeof(Xex2ImportHeader) + imports->sizeOfStringTable);

        uint32_t next = storageAddress;
        size_t resolved = 0;
        size_t functionRecords = 0;
        for (size_t i = 0; i < libraries.size(); i++)
        {
            const auto* names = libraries[i] == "xam.xex" ? &XamExports
                              : libraries[i] == "xboxkrnl.exe" ? &XboxKernelExports : nullptr;
            auto* descriptors = reinterpret_cast<const Xex2ImportDescriptor*>(library + 1);

            // XenonRecomp overwrites each function import's thunk with this pattern (nop, nop, nop, blr).
            static const uint32_t kThunk[4] = { 0x00000060, 0x00000060, 0x00000060, 0x2000804E };
            auto isThunk = [&](uint32_t slot) { return std::memcmp(base + slot, kThunk, sizeof(kThunk)) == 0; };

            for (uint32_t im = 0; im < library->numberOfImports; im++)
            {
                uint32_t slot = descriptors[im].firstThunk;
                if (isThunk(slot))
                    continue;  // a function's call stub, handled by the recompiled code

                // A function import is a record followed by its thunk. The loader points the record at
                // the thunk, so the game can take the function's address.
                if (im + 1 < library->numberOfImports && isThunk(descriptors[im + 1].firstThunk))
                {
                    store32(base, slot, descriptors[im + 1].firstThunk);
                    functionRecords++;
                    continue;
                }

                // Anything else is a variable. The record reads in host order after XenonRecomp's
                // in-place swap: ordinal in the low 16 bits.
                uint32_t record;
                std::memcpy(&record, base + slot, sizeof(record));
                uint32_t ordinal = record & 0xFFFF;

                std::string name = "ordinal_" + std::to_string(ordinal);
                if (names)
                {
                    auto it = names->find(ordinal);
                    if (it != names->end())
                        name = std::string(it->second).substr(7);  // drop "__imp__"
                }

                if (next + kVariableSlotSize > storageAddress + storageSize)
                {
                    log("out of storage for data imports at %s", name.c_str());
                    return resolved;
                }

                std::memset(base + next, 0, kVariableSlotSize);
                InitialiseVariable(base, name, next);
                store32(base, slot, next);
                log("variable %s!%s: slot 0x%08X -> 0x%08X", libraries[i].c_str(), name.c_str(), slot, next);
                next += kVariableSlotSize;
                resolved++;
            }

            library = reinterpret_cast<const Xex2ImportLibrary*>(
                reinterpret_cast<const char*>(library + 1) + library->numberOfImports * sizeof(Xex2ImportDescriptor));
        }
        log("function import records pointed at their thunks: %zu", functionRecords);
        return resolved;
    }
}
