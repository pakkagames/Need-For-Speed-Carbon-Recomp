// Downloadable content the player copied from their own Xbox 360 (runtime/kernel/dlc.cpp).
#pragma once
#include <filesystem>

namespace nfsc::dlc
{
    // Where the player puts package files: NFSC_DLC_DIR, else the DLC folder beside nfsc-data.
    std::filesystem::path Folder();
    // Unpacks every package there for this game into marketplaceFolder (content type 2), once per file.
    void Import(const std::filesystem::path& marketplaceFolder);
}
