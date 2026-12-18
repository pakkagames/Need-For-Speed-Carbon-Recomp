// Minimal stand-in for Xenia's base/filesystem.h.
#pragma once
#include <cstdio>
#include <filesystem>
namespace xe::filesystem {
inline FILE* OpenFile(const std::filesystem::path& path, const char* mode) { return std::fopen(path.string().c_str(), mode); }
inline bool CreateParentFolder(const std::filesystem::path& path) { std::error_code ec; std::filesystem::create_directories(path.parent_path(), ec); return !ec; }
}
