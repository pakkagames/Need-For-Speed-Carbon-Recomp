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

    // Where a file or folder is inside the image: absolute offset in the image file and size, so it can be
    // read in place (files on these discs are stored in one piece). False if there is no image or no such path.
    bool Locate(const std::vector<std::string>& parts, uint64_t& offset, uint64_t& size, bool& isDir);
    // The image file (NFSC_ISO), once Open() succeeded.
    std::filesystem::path ImagePath();

    // Copies the file at the given path components (case-insensitive) from the image into dest.
    // Returns false if there is no image or the file isn't in it.
    bool ExtractTo(const std::vector<std::string>& parts, const std::filesystem::path& dest);
}
