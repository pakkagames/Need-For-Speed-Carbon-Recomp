// Downloadable content the player copied from their own Xbox 360 (runtime/kernel/dlc.cpp).
#pragma once
#include <cstdint>
#include <filesystem>

namespace nfsc::dlc
{
    // Where the player puts package files: NFSC_DLC_DIR, else the DLC folder beside nfsc-data.
    std::filesystem::path Folder();
    // Unpacks every package there for this game into marketplaceFolder (content type 2), once per file.
    void Import(const std::filesystem::path& marketplaceFolder);
    // The licence bits the player's own packages grant (0 with none): what the game is told it owns.
    uint32_t LicenseMask();
}
