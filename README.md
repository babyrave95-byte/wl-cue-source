# WL Cue

Ett cue-baserat program för att spela upp video, ljud, bilder och text under föreställningar och evenemang, på Windows.
Man bygger en cuelista och trycker GO. Programmet spelar samma format som WLC Player, med samma avkodning:

| Format | Läsa |
|---|---|
| WLC1 (avkodas på grafikkortet) | ja |
| WLC2 | ja |
| ProRes 422 / 4444 (med alfa) | ja |
| HAP, HAP Alpha | ja |
| H.264, H.265 | ja |
| NotchLC | ja |
| Allt annat FFmpeg läser (bilder, WAV, MP3, AIFF, FLAC …) | ja |

## Ladda ner

Färdiga versioner finns på [utilities.widelane.se](https://utilities.widelane.se). Under **Releases** i det här (privata) projektet finns `WL-Cue-<version>-win-x64.zip`, releasen "latest" som byggs om vid varje ändring.
Versionen syns i programmet under **About**, i `.exe`-filens egenskaper och i filnamnet. Den ändras på ett ställe: överst i `CMakeLists.txt` (och i `website/info.json`, annars stannar bygget).
Packa upp hela mappen och starta `WL Cue.exe`. Det behöver filerna bredvid sig.
Kräver 64-bitars Windows 10 eller senare, en processor med AVX2 och en grafikdrivrutin med OpenGL 3.2.
Programmet är inte signerat, så Windows kan visa en blå varningsruta första gången: välj **Mer information** och sedan **Kör ändå**.

## Så fungerar det

- **Cuelistan:** dra in mediefiler så blir de cuer. Den bärnstensgula raden är *standby*: nästa cue som GO startar.
- **GO** (mellanslag) startar standby-cuen och flyttar fram. **Stoppa allt** (Esc) tonar ut allt; tryck igen för att stoppa direkt.
- **Cue-typer:** Video, Ljud, Bild, Text, Fade, Stopp, Grupp, Vänta, Anteckning och NDI in.
- **Väntetider:** *pre-wait* fördröjer starten. *Auto-continue* startar nästa cue (efter post-wait) när den här startar.
  *Auto-follow* startar nästa cue när den här är klar.
- **Grupper** startar allt inuti samtidigt. Dra en cue till en grupp med Skift nedtryckt för att lägga den i gruppen.
- **Fade** ändrar nivå och/eller opacitet på en annan cue (och allt i en grupp), och kan stoppa den när den är klar.
- **Utgångar:** en eller flera skärmar (Window > Outputs). Varje bild-cue väljer utgång, lager, opacitet, passning, skala, position och rotation.
  Utgångarna visas på skärmarna först när **Live on screens** är på (Ctrl+L); annars bara som förhandsvisning.
- **NDI och DeckLink:** utgångar kan skickas till NDI och till Blackmagic-kort, även som key/fill. Se nedan.
- **Ljud:** en mixer på 48 kHz för alla cuer, med samma klocka som bilden. Video med ljud spelar ljudet i synk.
- **Förberedelse:** cuen i standby och nästa öppnas och börjar avkodas i förväg, så att GO startar direkt.
- **Prestandarutan:** knappen längst ner till höger (eller Ctrl+Shift+P) visar bildfrekvens, bildtider, tappade bilder,
  diskläsning, data till grafikkortet, processor, grafikkortets belastning och minne, arbetsminne och ljudets avbrott.
- **Ångra** (Ctrl+Z), **spara** (Ctrl+S). Arbetsfilen (`.wlcue`) är läsbar JSON. Mediefiler i samma mapp sparas med relativa sökvägar,
  så att hela mappen kan flyttas till en annan dator.

## NDI

Kräver NDI Runtime eller NDI Tools på datorn (gratis från [ndi.video](https://ndi.video)). Det följer inte med WL Cue.

- **Skicka:** Window > Outputs, kryssa i *NDI: Send* och välj namn och bildfrekvens. Ljudmixen följer med om *Send the audio mix* är på.
  Med *Transparent (alpha)* skickas bilden med alfakanal.
- **Ta emot:** gör en NDI-cue (Ctrl+0) och välj källa. Den fungerar som andra bild-cuer: lager, opacitet, placering, fades och ljudnivå.
  Källan kopplas upp redan när cuen ligger i standby. Tappas den visas sista bilden tills den kommer tillbaka.

## Key/fill via DeckLink

Kräver ett Blackmagic DeckLink- eller UltraStudio-kort och Blackmagics *Desktop Video* (version 12 eller senare).

1. Window > Outputs: välj kortet under *DeckLink* och videoformatet under *Format*.
2. Välj *Key*: **External** skickar fill och key på två kontakter, **Internal** lägger bilden över kortets insignal, **Off** skickar bara bilden.
3. Slå på **Live** (Ctrl+L). Statusraden under utgången säger om kortet spelar, eller varför inte.

- Behövs ingen skärm för utgången, välj *No screen*. Då ritas bilden i kortets takt.
- Kort med flera kontakter (t.ex. Duo 2 och Quad 2) behöver en profil med två kontakter per enhet för key/fill. Den väljs i Desktop Video Setup.
- **Premultiplied** eller **Straight** fill måste stämma med mixerns inställning. Fel val syns som mörk eller ljus kant runt mjuka kanter.
- Bilden är 8 bitar per färg. I sammanflätade format (1080i50) skickas hela bilder, 25 per sekund.

## Kortkommandon

| Tangent | Gör |
|---|---|
| Mellanslag | GO |
| Esc | Stoppa allt (tona ut), två gånger = direkt |
| P | Pausa / fortsätt allt |
| Upp / Ned | Flytta standby |
| Ctrl+Upp / Ctrl+Ned | Flytta vald cue |
| Ctrl+1 … Ctrl+9 | Ny Video, Ljud, Bild, Text, Fade, Stopp, Grupp, Vänta, Anteckning |
| Ctrl+0 | Ny NDI-cue |
| Ctrl+D / Ctrl+G / Del | Duplicera / lägg i grupp / ta bort |
| Ctrl+L | Utgångar live på skärmarna |
| Ctrl+Shift+P | Prestandarutan |

## Bygga själv

Windows byggs av `.github/workflows/windows.yml` (MSYS2 CLANG64) och paketeras med `scripts/package_windows.py`.
Codec-koden hämtas från `widelane-codec-source` vid bygget, låst till en viss version (`WLCUE_CODEC_TAG` i `CMakeLists.txt`).

På Linux (för utveckling):

```bash
sudo apt install cmake ninja-build pkg-config libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libsdl2-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Självtest utan användare: `"WL Cue" --selftest show.wlcue --seconds 20 --shot bild.ppm`. Det trycker GO var tredje sekund,
skriver mätvärden varje sekund och avslutar med kod 0 om allt spelade utan fel.
`ctest --test-dir build` kör även DeckLink-koden mot ett låtsat kort (Linux) och NDI mot den riktiga runtimen om den finns
(`NDI_RUNTIME_DIR_V6` pekar ut mappen).
`tests/make_selftest.py <mapp> <ut.wlcue>` gör en sådan arbetsfil av en mapp med testfiler.

## Licens

WL Cue är fri programvara under GNU GPL, version 3 eller senare (se `LICENSE`), eftersom det innehåller FFmpeg med x264 och x265.
Källkoden till varje publicerad version finns i `wl-cue-source`.

NDI® är ett registrerat varumärke som tillhör Vizrt NDI AB.
