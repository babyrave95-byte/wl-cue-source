#pragma once
// Stänger filmer och ljud i en egen tråd. Att stänga en avkodare för 4K H.264 väntar in alla dess trådar och lämnar
// tillbaka flera hundra MB, vilket tar längre tid än en bildruta. I ritloopen gav det tappade bilder i filmen som spelar vidare.
#include <functional>

namespace media {

// Kör 'work' i städtråden, i tur och ordning. Det som återstår görs klart innan programmet avslutas.
void clean_up_later(std::function<void()> work);

}
