#pragma once
// Startar ett program och läser det som det skriver, rad för rad.
#include <functional>
#include <string>
#include <vector>

namespace convert {

std::string own_program();               // sökvägen till det program som körs nu
// Kör tills programmet är klart, eller stoppar det när keep_going svarar false (frågas minst 20 gånger i sekunden).
// Returnerar programmets svar, eller -1 om det inte gick att starta eller stoppades.
int run_process(const std::vector<std::string>& args, const std::function<void(const std::string&)>& line,
                const std::function<bool()>& keep_going);

}
