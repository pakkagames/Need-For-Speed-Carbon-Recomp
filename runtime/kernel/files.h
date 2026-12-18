#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace nfsc::files
{
    // Picks the game and data folders (see file_imports.cpp). Call once, before the game runs.
    void Initialise(const std::string& xexPath);

    // Closes the host file behind a handle, if it is one. Returns false for non-file handles.
    bool OnHandleClosed(uint32_t handle);

    // The writable data folder (nfsc-data).
    std::filesystem::path DataDir();

    // Makes "name:\..." paths resolve inside a host folder (content packages such as saves).
    void Mount(const std::string& name, const std::filesystem::path& folder);
    bool Unmount(const std::string& name);
}
