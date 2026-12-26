#pragma once
// En arbetsfil (.wlcue): cuelistan, utgångarna och inställningarna. Sparas som läsbar JSON.
#include "show/cue.h"
#include <functional>
#include <string>
#include <vector>

namespace show {

struct Workspace {
    std::string path;                    // tom = osparad
    std::vector<CuePtr> cues;            // översta nivån
    std::vector<Output> outputs{Output{}};
    Settings settings;
    uint32_t next_id = 1;
    bool dirty = false;

    CuePtr make(CueType type);           // ny cue med nytt id och nästa lediga nummer
    CuePtr find(uint32_t id) const;
    CuePtr parent_of(uint32_t id) const; // nullptr = översta nivån
    std::vector<CuePtr>* list_of(uint32_t id);   // listan som cuen ligger i
    int index_in_list(uint32_t id) const;
    void for_each(const std::function<void(const CuePtr&, int depth)>& fn) const;
    std::string next_number() const;
    bool remove(uint32_t id);
    CuePtr duplicate(uint32_t id);
    std::string label(uint32_t id) const; // "3 · Intro" för fade- och stopp-mål

    // Sökvägar: absolut i minnet, relativ till arbetsfilen på disk när filen ligger under samma mapp.
    std::string resolve(const std::string& file) const;
    std::string relative(const std::string& file) const;

    std::string to_json() const;
    bool from_json(const std::string& text, std::string& error);
    bool save(const std::string& path, std::string& error);
    bool load(const std::string& path, std::string& error);
};

}
