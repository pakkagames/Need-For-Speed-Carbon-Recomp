#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Reads files straight from the user's own Xbox 360 disc image (XDVDFS), for files that the
// extracted game folder is missing or has empty (some extraction tools fail on the largest files).
namespace nfsc::iso
{
    // Opens the image named by NFSC_ISO, if set. Safe to call more than once.
    bool Open();

    // Copies the file at the given path components (case-insensitive) from the image into dest.
    // Returns false if there is no image or the file isn't in it.
    bool ExtractTo(const std::vector<std::string>& parts, const std::filesystem::path& dest);
}
