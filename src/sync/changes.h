#pragma once
// Skillnaden mellan två lägen av en visning, och hur den läggs in i ett tredje.
// En extra dator skickar bara det den själv har ändrat. Det som huvuddatorn har ändrat under tiden ligger kvar.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <functional>
#include <set>
#include <string>

namespace netsync {

using json = nlohmann::json;

// 'base' och 'mine' är hela visningar, som Workspace::to_json. Skärmar och ljudkort hör till varje dator och räknas inte.
json changes_between(const json& base, const json& mine);
int change_count(const json& changes);                       // cuer, listor och inställningar som skiljer
std::set<uint32_t> changed_cues(const json& changes);        // ändrade och borttagna, inte nya
// Lägger in ändringarna i 'show'. Fel = "" när det gick. Det som gällde något som inte finns kvar hoppas över.
std::string apply_changes(json& show, const json& changes);
json hardware_of(const json& output);                        // det som hör till datorn, inte till visningen
void each_file(json& changes, const std::function<void(json&)>& fn);

}
