#include "sync/changes.h"
#include <algorithm>
#include <map>
#include <vector>

namespace netsync {

namespace {

struct Node {
    json fields;
    uint32_t parent = 0;
    std::vector<uint32_t> children;
};

struct Tree {
    std::map<uint32_t, Node> nodes;      // 0 = roten, med listorna
    std::vector<uint32_t> order;         // som de står, föräldern först
};

void read(Tree& t, uint32_t parent, const json& cues) {
    if (!cues.is_array()) return;
    for (const auto& c : cues) {
        if (!c.is_object()) continue;
        const uint32_t id = c.value("id", 0u);
        if (!id || t.nodes.count(id)) continue;
        Node n;
        n.fields = c;
        n.fields.erase("children");
        n.fields.erase("id");
        n.parent = parent;
        t.nodes[id] = std::move(n);
        t.nodes[parent].children.push_back(id);
        t.order.push_back(id);
        if (c.contains("children")) read(t, id, c["children"]);
    }
}

Tree tree_of(const json& show) {
    Tree t;
    t.nodes[0];
    json lists = json::array();
    if (show.contains("lists")) lists = show["lists"];
    else {
        json l = show.contains("list") ? show["list"] : json{{"id", 0}, {"name", "Main list"}};
        l["cues"] = show.value("cues", json::array());
        lists.push_back(l);
    }
    for (const auto& l : lists) {
        const uint32_t id = l.value("id", 0u);
        if (!id || t.nodes.count(id)) continue;
        Node n;
        n.fields = l;
        n.fields.erase("cues");
        n.fields.erase("id");
        n.fields["type"] = "list";
        t.nodes[id] = std::move(n);
        t.nodes[0].children.push_back(id);
        t.order.push_back(id);
        read(t, id, l.value("cues", json::array()));
    }
    return t;
}

json cues_of(const Tree& t, uint32_t parent) {
    json out = json::array();
    for (const uint32_t id : t.nodes.at(parent).children) {
        const Node& n = t.nodes.at(id);
        json c = n.fields;
        c["id"] = id;
        if (!n.children.empty() || n.fields.value("type", "") == "group") c["children"] = cues_of(t, id);
        out.push_back(c);
    }
    return out;
}

void write(json& show, const Tree& t) {
    show.erase("lists"); show.erase("list"); show.erase("cues");
    json lists = json::array();
    for (const uint32_t id : t.nodes.at(0).children) lists.push_back({{"id", id}, {"name", t.nodes.at(id).fields.value("name", "List")}, {"cues", cues_of(t, id)}});
    show["version"] = lists.size() > 1 ? 2 : 1;
    if (lists.size() == 1) {
        show["list"] = {{"id", lists[0]["id"]}, {"name", lists[0]["name"]}};
        show["cues"] = lists[0]["cues"];
    } else show["lists"] = lists;
}

void detach(Tree& t, uint32_t id) {
    auto& list = t.nodes.at(t.nodes.at(id).parent).children;
    list.erase(std::remove(list.begin(), list.end(), id), list.end());
}

// De i 'now' som står i samma ordning som förut, så många som möjligt. Bara resten behöver flyttas.
std::set<uint32_t> unmoved(const std::vector<uint32_t>& now, const std::vector<uint32_t>& before) {
    std::map<uint32_t, int> at;
    for (size_t k = 0; k < before.size(); ++k) at[before[k]] = int(k);
    std::vector<uint32_t> ids;
    for (const uint32_t id : now) if (at.count(id)) ids.push_back(id);
    std::vector<size_t> tails;
    std::vector<int> from(ids.size(), -1);
    for (size_t k = 0; k < ids.size(); ++k) {
        const auto it = std::lower_bound(tails.begin(), tails.end(), at[ids[k]], [&](size_t a, int v) { return at[ids[a]] < v; });
        if (it != tails.begin()) from[k] = int(*std::prev(it));
        if (it == tails.end()) tails.push_back(k); else *it = k;
    }
    std::set<uint32_t> out;
    for (int k = tails.empty() ? -1 : int(tails.back()); k >= 0; k = from[size_t(k)]) out.insert(ids[size_t(k)]);
    return out;
}

const char* const OWN[] = {"display", "fullscreen", "enabled", "delay_ms", "ndi", "decklink"};
const char* const OWN_SETTINGS[] = {"audio_device", "vsync"};

json shared_outputs(const json& show) {
    json outs = show.value("outputs", json::array());
    for (auto& o : outs) for (const char* k : OWN) o.erase(k);
    return outs;
}

bool number_near(const json& a, const json& b) {
    if (a.is_number() && b.is_number()) { const double x = a.get<double>(), y = b.get<double>(); return x == y || std::abs(x - y) <= 1e-9 * std::max(std::abs(x), std::abs(y)); }
    return a == b;
}

}

json hardware_of(const json& output) {
    json h = json::object();
    for (const char* k : OWN) if (output.contains(k)) h[k] = output[k];
    return h;
}

json changes_between(const json& base, const json& mine) {
    const Tree a = tree_of(base), b = tree_of(mine);
    json out{{"add", json::array()}, {"set", json::array()}, {"place", json::array()}, {"remove", json::array()}, {"settings", json::object()}};
    for (const uint32_t id : a.order) if (!b.nodes.count(id)) out["remove"].push_back(id);
    for (const uint32_t id : b.order) {
        const Node& n = b.nodes.at(id);
        const auto old = a.nodes.find(id);
        if (old == a.nodes.end()) { out["add"].push_back({{"id", id}, {"fields", n.fields}}); continue; }
        json set = json::object(), gone = json::array();
        for (const auto& [k, v] : n.fields.items())
            if (k != "expanded" && (!old->second.fields.contains(k) || !number_near(old->second.fields[k], v))) set[k] = v;
        for (const auto& [k, v] : old->second.fields.items()) if (!n.fields.contains(k)) gone.push_back(k);
        if (!set.empty() || !gone.empty()) out["set"].push_back({{"id", id}, {"fields", set}, {"gone", gone}});
    }
    std::vector<uint32_t> parents{0};
    parents.insert(parents.end(), b.order.begin(), b.order.end());
    for (const uint32_t parent : parents) {
        const auto& now = b.nodes.at(parent).children;
        const auto old = a.nodes.find(parent);
        const auto keep = old == a.nodes.end() ? std::set<uint32_t>() : unmoved(now, old->second.children);
        uint32_t after = 0;
        for (const uint32_t id : now) {
            if (!keep.count(id)) out["place"].push_back({{"id", id}, {"parent", parent}, {"after", after}});
            after = id;
        }
    }
    if (const json o = shared_outputs(mine); o != shared_outputs(base)) out["outputs"] = o;
    const json sa = base.value("settings", json::object()), sb = mine.value("settings", json::object());
    for (const auto& [k, v] : sb.items()) {
        if (std::any_of(std::begin(OWN_SETTINGS), std::end(OWN_SETTINGS), [&, key = k](const char* o) { return key == o; })) continue;
        if (!sa.contains(k) || !number_near(sa[k], v)) out["settings"][k] = v;
    }
    return out;
}

int change_count(const json& c) {
    std::set<uint32_t> ids;
    for (const char* k : {"add", "set", "place"}) for (const auto& o : c.value(k, json::array())) ids.insert(o.value("id", 0u));
    for (const auto& id : c.value("remove", json::array())) ids.insert(id.get<uint32_t>());
    return int(ids.size() + c.value("settings", json::object()).size()) + (c.contains("outputs") ? 1 : 0);
}

std::set<uint32_t> changed_cues(const json& c) {
    std::set<uint32_t> ids;
    for (const auto& o : c.value("set", json::array())) ids.insert(o.value("id", 0u));
    for (const auto& id : c.value("remove", json::array())) ids.insert(id.get<uint32_t>());
    return ids;
}

void each_file(json& changes, const std::function<void(json&)>& fn) {
    for (const char* k : {"add", "set"})
        if (changes.contains(k)) for (auto& o : changes[k]) if (o.contains("fields") && o["fields"].contains("file") && o["fields"]["file"].is_string()) fn(o["fields"]["file"]);
}

std::string apply_changes(json& show, const json& c) {
    try {
        Tree t = tree_of(show);
        std::set<uint32_t> fresh;
        for (const auto& o : c.at("add")) {
            const uint32_t id = o.at("id");
            if (!id || id >= 0x7fffffff || t.nodes.count(id)) return "The new cues could not be added. Try again.";
            Node n;
            n.fields = o.at("fields");
            n.parent = 0xffffffff;       // står ingenstans än
            t.nodes[id] = std::move(n);
            fresh.insert(id);
        }
        for (const auto& o : c.at("set")) {
            const auto it = t.nodes.find(o.at("id").get<uint32_t>());
            if (it == t.nodes.end() || !it->first) continue;
            for (const auto& [k, v] : o.at("fields").items()) it->second.fields[k] = v;
            for (const auto& k : o.at("gone")) it->second.fields.erase(k.get<std::string>());
        }
        auto is_list = [&](uint32_t id) { return t.nodes.at(id).fields.value("type", "") == "list"; };
        for (const auto& o : c.at("place")) {
            const uint32_t id = o.at("id"), after = o.at("after");
            uint32_t parent = o.at("parent");
            if (!id || !t.nodes.count(id)) continue;
            // Gruppen eller listan kan vara borttagen under tiden: då hamnar cuen sist i den första listan.
            const bool lost = !t.nodes.count(parent) || (is_list(id) != (parent == 0));
            if (lost) { if (is_list(id) || t.nodes[0].children.empty()) continue; parent = t.nodes[0].children.front(); }
            bool inside = false;         // en grupp kan inte ligga i sig själv
            for (uint32_t p = parent; p && p != 0xffffffff && !inside; p = t.nodes.at(p).parent) inside = p == id;
            if (inside) continue;
            if (!fresh.erase(id)) detach(t, id);
            auto& list = t.nodes.at(parent).children;
            auto at = std::find(list.begin(), list.end(), after);
            if (lost || (after && at == list.end())) at = list.end();
            else at = after ? std::next(at) : list.begin();
            list.insert(at, id);
            t.nodes.at(id).parent = parent;
        }
        for (const uint32_t id : fresh) t.nodes.erase(id);
        // Innehållet först. En grupp eller lista som har fått något nytt under tiden får vara kvar.
        std::set<uint32_t> remove;
        for (const auto& id : c.at("remove")) remove.insert(id.get<uint32_t>());
        for (bool again = true; again;) {
            again = false;
            for (auto it = remove.begin(); it != remove.end();) {
                const auto n = t.nodes.find(*it);
                if (n == t.nodes.end() || !*it) { it = remove.erase(it); continue; }
                if (!n->second.children.empty() || (is_list(*it) && t.nodes[0].children.size() < 2)) { ++it; continue; }
                detach(t, *it);
                t.nodes.erase(n);
                it = remove.erase(it);
                again = true;
            }
        }
        if (t.nodes.at(0).children.empty()) return "The show has no cue list";
        write(show, t);
        if (c.contains("outputs")) {
            const json old = show.value("outputs", json::array());
            json outs = c.at("outputs");
            for (size_t k = 0; k < outs.size(); ++k) {
                // Skärmen hör till namnet. En utgång med nytt namn är den som stod på samma plats, om inte den finns kvar.
                const json* from = nullptr;
                for (const auto& o : old) if (o.value("name", "") == outs[k].value("name", "")) from = &o;
                if (!from && k < old.size() && std::none_of(outs.begin(), outs.end(), [&](const json& o) { return o.value("name", "") == old[k].value("name", ""); })) from = &old[k];
                const json h = from ? hardware_of(*from) : json{{"display", -1}};
                for (const auto& [key, v] : h.items()) outs[k][key] = v;
            }
            show["outputs"] = outs;
        }
        for (const auto& [k, v] : c.at("settings").items()) if (std::none_of(std::begin(OWN_SETTINGS), std::end(OWN_SETTINGS), [&, key = k](const char* o) { return key == o; })) show["settings"][k] = v;
    } catch (const std::exception&) {
        return "The changes could not be read";
    }
    return "";
}

}
