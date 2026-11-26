// File system locations and UTF-8 paths. AirDrop names are UTF-8; on Windows a
// std::string turned into a path directly would be read in the ANSI code page.
#pragma once
#include <filesystem>
#include <string>

namespace c5::pc {

std::filesystem::path utf8_path(const std::string &s);
std::string path_utf8(const std::filesystem::path &p);

// The user's Downloads folder, where received files go.
std::filesystem::path downloads_dir();
// Folder for the program's own data (certificate, settings), created if missing.
std::filesystem::path data_dir();

}  // namespace c5::pc
