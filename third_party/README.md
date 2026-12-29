# Tredjepartsfiler

Bara gränssnitt (headers). Själva biblioteken laddas från datorn när programmet körs och följer inte med.

- `ndi/`: NDI SDK:s headers, MIT-licens (står i varje fil). NDI® är ett registrerat varumärke som tillhör Vizrt NDI AB, https://ndi.video
- `decklink/linux/`: Blackmagic DeckLink SDK 12.0, fri licens (står i varje fil).
  Används även på Mac: gränssnitten är desamma, men texter är `CFString`. `src/io/decklink.cpp` sköter skillnaden.
- `decklink/win/DeckLinkAPI.h`: genererad ur samma SDK:s IDL med `widl -h`, utan de gamla `_vXX`-gränssnitten och utan C-varianten.
  Version 12.0 är vald för att både äldre och nyare Desktop Video-drivrutiner har de gränssnitten.
