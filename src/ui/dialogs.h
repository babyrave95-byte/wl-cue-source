#pragma once
// Systemets egna fil-dialoger: Utforskaren på Windows, Finder på Mac, zenity på Linux.
#include <string>
#include <vector>

namespace ui {

enum class FileFilter { Media, Audio, Video, Image, Font, Workspace };

std::vector<std::string> open_files(const char* title, FileFilter filter, bool multiple);
std::string save_file(const char* title, const std::string& suggested_name);

}
