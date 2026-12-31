// Ändringar från en extra dator: slumpade visningar ska gå att återskapa, och två som ändrar samtidigt får båda med sitt.
#include "sync/changes.h"
#include <cstdio>
#include <random>
using netsync::json;
static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

static json cue(uint32_t id, const char* name, json kids = nullptr) {
    json c{{"id", id}, {"type", kids.is_null() ? "video" : "group"}, {"name", name}, {"opacity", 1.0}};
    if (!kids.is_null()) c["children"] = kids;
    return c;
}
static json show(json cues) {
    return {{"format", "wlcue"}, {"version", 1}, {"outputs", {{{"name", "Main"}, {"display", 2}, {"width", 1920}}}}, {"settings", {{"master_db", 0}, {"audio_device", "x"}}}, {"list", {{"id", 1}, {"name", "Main list"}}}, {"cues", cues}};
}
static std::string ids(const json& cues) {
    std::string s;
    for (const auto& c : cues) { s += std::to_string(c["id"].get<int>()); if (c.contains("children")) s += "(" + ids(c["children"]) + ")"; s += " "; }
    return s;
}

int main() {
    const json base = show({cue(2, "a"), cue(3, "b"), cue(4, "g", {cue(5, "c"), cue(6, "d")}), cue(7, "e")});
    CHECK(netsync::change_count(netsync::changes_between(base, base)) == 0);
    {   // Den ena byter namn, lägger till och flyttar. Den andra ändrar en annan egenskap på samma cue och tar bort en.
        json mine = base, theirs = base;
        mine["cues"] = {cue(7, "e"), cue(2, "new name"), cue(3, "b"), cue(1000, "added"), cue(4, "g", {cue(6, "d"), cue(5, "c")})};
        theirs["cues"][0]["opacity"] = 0.5;
        theirs["cues"].erase(1);
        const json c = netsync::changes_between(base, mine);
        CHECK(c["place"].size() == 3 && netsync::changed_cues(c) == std::set<uint32_t>{2});
        CHECK(netsync::apply_changes(theirs, c).empty());
        std::printf("%s\n", ids(theirs["cues"]).c_str());
        CHECK(ids(theirs["cues"]) == "7 2 4(6 5 ) 1000 ");       // 1000 stod efter 3, som är borta
        CHECK(theirs["cues"][1]["name"] == "new name" && theirs["cues"][1]["opacity"] == 0.5);
    }
    {   // Gruppen tas bort här, medan någon annan lägger något i den
        json mine = base, theirs = base;
        mine["cues"].erase(2);
        theirs["cues"][2]["children"].push_back(cue(50, "late"));
        CHECK(netsync::apply_changes(theirs, netsync::changes_between(base, mine)).empty());
        CHECK(ids(theirs["cues"]) == "2 3 4(50 ) 7 ");
        // Och tvärtom: något läggs i en grupp som är borta
        mine = base; theirs = base;
        mine["cues"][2]["children"].push_back(cue(51, "in"));
        theirs["cues"].erase(2);
        CHECK(netsync::apply_changes(theirs, netsync::changes_between(base, mine)).empty());
        CHECK(ids(theirs["cues"]) == "2 3 7 51 ");
    }
    {   // Varandras grupper: ingen ring
        const json two = show({cue(2, "x", json::array()), cue(3, "y", json::array())});
        json mine = two, theirs = two;
        mine["cues"] = json::array({cue(3, "y", json::array({cue(2, "x", json::array())}))});
        theirs["cues"] = json::array({cue(2, "x", json::array({cue(3, "y", json::array())}))});
        CHECK(netsync::apply_changes(theirs, netsync::changes_between(two, mine)).empty());
        CHECK(ids(theirs["cues"]) == "2(3() ) ");
    }
    {   // Skärmen och ljudkortet är huvuddatorns egna
        json mine = base, theirs = base;
        mine["outputs"][0]["display"] = 0;
        mine["settings"]["audio_device"] = "laptop";
        CHECK(netsync::change_count(netsync::changes_between(base, mine)) == 0);
        mine["outputs"][0]["width"] = 3840;
        mine["outputs"].push_back({{"name", "Side"}, {"display", 0}, {"width", 800}});
        mine["settings"]["master_db"] = -6;
        const json c = netsync::changes_between(base, mine);
        CHECK(netsync::change_count(c) == 2 && netsync::apply_changes(theirs, c).empty());
        CHECK(theirs["outputs"][0]["display"] == 2 && theirs["outputs"][0]["width"] == 3840 && theirs["outputs"][1]["display"] == -1);
        CHECK(theirs["settings"]["master_db"] == -6 && theirs["settings"]["audio_device"] == "x");
    }
    CHECK(!netsync::apply_changes(*new json(base), json{{"add", 5}}).empty());
    CHECK(!netsync::apply_changes(*new json(base), netsync::changes_between(show({cue(3, "b")}), base)).empty());     // samma id finns redan

    // Slump: vilka två lägen som helst
    std::mt19937 rng(7);
    auto any = [&](uint32_t n) { return uint32_t(rng() % n); };
    for (int round = 0; round < 3000; ++round) {
        auto make = [&] {
            json lists = json::array();
            std::vector<uint32_t> pool;
            for (uint32_t id = 10; id < 40; ++id) if (any(4)) pool.push_back(id);
            std::shuffle(pool.begin(), pool.end(), rng);
            const uint32_t n = 1 + any(3);
            for (uint32_t l = 0; l < n; ++l) lists.push_back({{"id", 1 + l}, {"name", "L" + std::to_string(any(3))}, {"cues", json::array()}});
            for (const uint32_t id : pool) {
                json* to = &lists[any(n)]["cues"];
                for (int deep = 0; deep < 3 && !to->empty(); ++deep) { json& last = to->back(); if (last["type"] == "group" && any(2)) to = &last["children"]; else break; }
                json c{{"id", id}, {"type", id % 5 ? "text" : "group"}, {"name", std::to_string(any(4))}};
                if (any(2)) c["notes"] = "n";
                if (id % 5 == 0) c["children"] = json::array();
                to->push_back(c);
            }
            json s{{"format", "wlcue"}, {"version", n > 1 ? 2 : 1}, {"outputs", json::array()}, {"settings", {{"master_db", any(3)}}}};
            if (n > 1) s["lists"] = lists; else { s["list"] = {{"id", lists[0]["id"]}, {"name", lists[0]["name"]}}; s["cues"] = lists[0]["cues"]; }
            return s;
        };
        const json a = make(), b = make();
        json x = a;
        const std::string e = netsync::apply_changes(x, netsync::changes_between(a, b));
        if (!e.empty() || x != b) { CHECK(!"round trip"); std::printf("%s\n%s\n%s\n", a.dump().c_str(), b.dump().c_str(), x.dump().c_str()); break; }
    }
    std::printf(failed ? "%d failed\n" : "changes ok\n", failed);
    return failed ? 1 : 0;
}
