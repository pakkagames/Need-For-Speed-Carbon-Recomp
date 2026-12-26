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
    // Where test screenshots go: NFSC_FRAMES_DIR (the build script's test runs set dev\test-frames).
    // Empty when it isn't set: a normal play session writes no frame files at all.
    std::filesystem::path FramesDir();
    // Where photos (F12, LB + Y) go: NFSC_PHOTO_DIR (the Play file sets the game folder's Photos),
    // else nfsc-data/photos.
    std::filesystem::path PhotosDir();

    // Makes "name:\..." paths resolve inside a host folder (content packages such as saves).
    void Mount(const std::string& name, const std::filesystem::path& folder);
    bool Unmount(const std::string& name);
}
