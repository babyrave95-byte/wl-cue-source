#pragma once
// Filer som hör till en visning, när de skickas mellan datorer.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace netsync {

struct File {
    std::string name;                    // i mottagarens mapp, utan mappar i
    std::string path;                    // på den här datorn, tom hos mottagaren
    uint64_t size = 0;
    std::string mark;                    // innehållets märke: storleken och prov från flera ställen i filen
};

std::string mark_of(const std::string& path, uint64_t& size);   // tom = går inte att läsa. Sparas per fil, storlek och ändringstid
bool safe_name(const std::string& name);                        // ett vanligt filnamn, inte en väg någon annanstans
// Unika namn, även när två filer i olika mappar heter lika. 'names' minns vilka som redan har fått ett, så att de inte byter.
std::vector<File> name_files(const std::vector<std::string>& paths, std::map<std::string, std::string>& names);

}
