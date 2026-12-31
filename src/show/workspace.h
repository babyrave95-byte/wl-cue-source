#pragma once
// En arbetsfil (.wlcue): cuelistan, utgångarna och inställningarna. Sparas som läsbar JSON.
#include "show/cue.h"
#include <functional>
#include <string>
#include <vector>

namespace show {

struct Workspace {
    std::string path;                    // tom = osparad
    std::vector<CuePtr> lists;           // cuelistorna, minst en. Varje lista är en cue av typen List med cuerna i children
    uint32_t current = 0;                // listan som visas och som GO gäller. Sparas inte i filen
    std::vector<Output> outputs{Output{}};
    Settings settings;
    uint32_t next_id = 1;
    bool dirty = false;

    Workspace();
    CuePtr list() const;                 // den aktuella listan
    std::vector<CuePtr>& cues() const { return list()->children; }   // dess översta nivå
    CuePtr add_list(const std::string& name);
    CuePtr home_of(uint32_t id) const;   // listan som cuen ligger i, eller listan själv
    bool inside(uint32_t id, uint32_t container) const;   // är cuen container, eller ligger den i den
    CuePtr make(CueType type);           // ny cue med nytt id och nästa lediga nummer
    CuePtr find(uint32_t id) const;
    CuePtr parent_of(uint32_t id) const; // gruppen eller listan den ligger i
    std::vector<CuePtr>* list_of(uint32_t id);   // listan som cuen ligger i
    int index_in_list(uint32_t id) const;
    void for_each(const std::function<void(const CuePtr&, int depth)>& fn) const;   // alla cuer i alla listor, inte listorna själva
    std::string next_number() const;
    bool remove(uint32_t id);
    CuePtr duplicate(uint32_t id);
    // Urklipp: cuerna som text, med hela sökvägar, så att de går att klistra in i en annan visning. 'show' är visningens märke.
    std::string copy(const std::vector<CuePtr>& cues, const std::string& show) const;
    static bool can_paste(const std::string& text);
    // Nya cuer ur texten, med egna id och nummer, som ännu inte ligger i någon lista. Tom = texten är inte cuer.
    std::vector<CuePtr> paste(const std::string& text, const std::string& show);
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
