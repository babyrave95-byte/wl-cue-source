#pragma once
// Svaret på hur många WLC1-filmer i 4K50 datorn klarar, och hur mycket av det som utlovas.
#include <algorithm>
#include <string>

namespace perf {

struct Capacity {
    bool known = false;
    int films = 0, clean = 0; // så många gick bra, korniga och rena
    double read = 0;          // antal korniga som läsningen och processorn hinner med, räknat från sista steget, utan marginal
    double gpu = 0;           // och grafikkortet, med marginal
    bool disk_first = false;  // disken tar slut före processorn
    double disk_mb = 0;       // MB/s
    double film_mb = 0;       // MB/s för en film
    std::string volume;
    std::string remote;       // programmet för fjärrskrivbord som var anslutet när det mättes
    int count() const;        // det som utlovas för korniga filmer, med marginal
    int count_clean() const;  // och för rena, som är mindre på disken
    std::string text() const; // "5" eller "5 to 8"
    const char* limit() const;
};

inline int Capacity::count() const { return known ? films : 0; }

inline int Capacity::count_clean() const { return known ? std::max(films, clean) : 0; }

inline std::string Capacity::text() const {
    const int a = count(), b = count_clean();
    return a == b ? std::to_string(a) : std::to_string(a) + " to " + std::to_string(b);
}

// Det som utlovas efter mätningen. Rena filmer kan startas många på en gång, och just starten tappar bilder innan mätningens tak
// är nått (RTX 3070 Laptop: 8 mättes, 6 gick utan en tappad bild, 8 tappade sex bilder i början). Med fjärrskrivbord anslutet
// klarade samma dator en film mindre av varje sort (3 korniga och 5 rena, i stället för 5 och 6).
inline void promise(Capacity& c) {
    c.clean = c.clean > 2 ? c.clean * 4 / 5 : c.clean;
    if (!c.remote.empty()) for (int* n : {&c.films, &c.clean}) if (*n > 1) --*n;
    c.clean = std::max(c.films, c.clean);
}

}
