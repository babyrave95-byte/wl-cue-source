# WL Cue

Ett cue-baserat program för att spela upp video, ljud, bilder och text under föreställningar och evenemang, på Windows och Mac.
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
Versionen syns i programmet under **About**, i filens egenskaper och i filnamnet. Den ändras på ett ställe: överst i `CMakeLists.txt` (och i `website/info.json`, annars stannar bygget).

**Windows:** Packa upp hela mappen och starta `WL Cue.exe`. Det behöver filerna bredvid sig.
Kräver 64-bitars Windows 10 eller senare, en processor med AVX2 och en grafikdrivrutin med OpenGL 3.2.
Programmet är inte signerat, så Windows kan visa en blå varningsruta första gången: välj **Mer information** och sedan **Kör ändå**.

**Mac:** Kräver Apple Silicon (M1 eller senare) och macOS 15 eller senare. Paketet `WL-Cue-<version>-mac-arm64.dmg` byggs på en Mac med `scripts/package_mac.py`.
Öppna filen och dra WL Cue till Applications. Programmet är inte signerat, så macOS stoppar det första gången:
öppna **Systeminställningar > Integritet och säkerhet** och välj **Öppna ändå**.

## Så fungerar det

- **Cuelistan:** dra in mediefiler så blir de cuer. Den bärnstensgula raden är *standby*: nästa cue som GO startar.
- **GO** (mellanslag) startar standby-cuen och flyttar fram. **Stoppa allt** (Esc) tonar ut allt; tryck igen för att stoppa direkt.
- **Flera cuelistor:** flikarna ovanför listan. **+** gör en ny, dubbelklick byter namn, högerklick ger fler val. Varje lista har sin egen standby,
  och det som spelar fortsätter när du byter flik (Ctrl+Vänster / Ctrl+Höger). En grön prick visar att något i listan spelar.
- **Snabbknappar** under GO gör en tom cue efter den valda. Dra en knapp till listan för att välja plats. Fyll i filen under **Media**.
- **Flytta och markera:** dra cuer mellan raderna, mitt på en grupp för att lägga dem i den, eller till en annan flik.
  Skift-klick markerar en rad cuer och Ctrl-klick (Cmd på Mac) en i taget. Det du ändrar i inspektören ändras på alla markerade.
- **Högerklick** på en cue: byt ut filen, välj en av nio färger, flytta till en annan lista med mera.
- **Byt namn:** dubbelklicka på namnet i listan. Enter sparar, Esc ångrar.
- **Listans storlek:** de fyra A:na till höger om flikarna, eller Window > Cue list size. Valet sparas på datorn, inte i visningen.
- **Klippet:** fliken **Clip** på video- och ljudcuer visar ljudets vågform. Dra eller scrolla för att spola. För film visas bilden på platsen.
  Spelar cuen hoppar den dit när du släpper. **Play from here** startar cuen från den vita linjen.
  Handtagen nere är start och slut. De bärnstensgula prickarna uppe är ljudets toning in och ut. Bilden i en film har en egen intoning under **Picture**.
- **Active cues:** dra i stapeln för att spola. Finns det flera cuelistor står det vilken lista cuen spelas från. Klicka på namnet för att visa listan.
- **Cue-typer:** Video, Ljud, Bild, Text, Fade, Stopp, Grupp, Vänta, Anteckning och NDI in.
- **Övergång:** skjuter du av nästa cue tonar den över från det som redan spelar i samma lager. Se nedan.
- **Triggers:** en cue kan också starta av en tangent, MIDI eller ett klockslag. Se nedan.
- **Väntetider:** *pre-wait* fördröjer starten. *Auto-continue* startar nästa cue (efter post-wait) när den här startar.
  *Auto-follow* startar nästa cue när den här är klar. Med minus i post-wait, till exempel -3, startar den 3 sekunder innan den här är slut.
  Kolumnerna Pre och Post syns bara när någon cue i listan använder dem.
- **Grupper** har sex lägen (fliken **Group**): starta första cuen och öppna gruppen (förvalt), starta första cuen och gå förbi, allt samtidigt,
  spellista (med egen övergångstid, och loop om man vill), en slumpvald cue eller ett **bildspel**.
- **Bildspel:** visar gruppens bilder och filmer en i taget, i listans ordning eller slumpad (ny ordning varje varv). Bilderna anpassas till utgångens
  format och zoomar sakta in eller ut. *Automatic* fyller ut kanterna när högst en femtedel av bilden försvinner, annars visas hela bilden med luft runt om.
  Två stående bilder visas bredvid varandra (på en stående utgång två liggande ovanpå varandra). I listans ordning måste de ligga intill varandra.
  Filmer spelas hela och står still. Ljud-cuer i gruppen hoppas över: lägg musiken och bildspelet i en grupp som startar allt samtidigt.
- **Kopiera och klistra in:** Ctrl+C och Ctrl+V på markerade cuer eller hela grupper, även till en annan lista eller en annan visning. Kopiorna får egna
  nummer och inga triggers. En fade som kopieras tillsammans med sitt mål gäller kopian av målet.
- **Bilder och filmer från mobiler** vänds som filen säger. Filmer som är vridna så frågas det inte om WLC1 för, eftersom vridningen försvinner då.
- **Fade** ändrar nivå och/eller opacitet på en cue, en grupp eller en hel lista, och kan stoppa den när den är klar.
  **Advanced** tonar även skala, position, rotation och panorering.
- **Stopp** och **Vänta** kan också gälla en grupp eller en lista. Vänta räknar en tid, eller väntar tills målet har spelat klart.
- **Utgångar:** en eller flera skärmar (Window > Outputs). Varje bild-cue väljer utgång, lager, opacitet, passning, skala, position och rotation.
  Utgångarna visas på skärmarna först när **Live on screens** är på (Ctrl+L); annars bara som förhandsvisning.
- **Virtuell utgång:** en stor bild som sprids över flera skärmar. Se nedan.
- **Ändra direkt:** opacitet, nivå, placering, skala och lager ändras på en gång i preview och live, även när cuen är pausad.
- **NDI och DeckLink:** utgångar kan skickas till NDI och till Blackmagic-kort, även som key/fill. Se nedan.
- **Ljud:** en mixer på 48 kHz för alla cuer, med samma klocka som bilden. Video med ljud spelar ljudet i synk.
- **Förberedelse:** cuen i standby och nästa öppnas och börjar avkodas i förväg, så att GO startar direkt.
- **Prestandarutan:** knappen längst ner till höger (eller Ctrl+Shift+P) visar bildfrekvens, bildtider, tappade bilder,
  diskläsning, data till grafikkortet, processor, grafikkortets belastning och minne, arbetsminne och ljudets avbrott.
- **Hur många filmer klarar datorn?** Prestandarutan visar ungefär hur många WLC1-filmer i 4K50 som går samtidigt, till exempel "5 to 8": den låga siffran
  för korniga bilder, den höga för rena. Det mäts i bakgrunden de första sekunderna efter start, mot disken där visningens filmer ligger, och sparas i en vecka.
  Mätningen avbryts om du startar en cue. *Again* mäter om.
- **Konvertering till WLC1:** när du drar in en film som inte redan är WLC1 eller HAP frågar WL Cue om den ska konverteras, och visar hur lång tid
  det tar, hur stor filen är och hur stor den nya blir. Tiden mäts på din dator med början av filmen. Se nedan.
- **Nedräkning i WL Timer:** WL Timer kan visa hur lång tid som är kvar av cuen. Se nedan.
- **Flera datorer i synk:** en huvuddator och följare som spelar samma visning på sina egna skärmar. Visningen och filerna skickas ut av sig själva. Se nedan.
- **Companion:** styr WL Cue från en Stream Deck med vår egen modul. Se nedan.
- **Ångra** (Ctrl+Z), **spara** (Ctrl+S). Arbetsfilen (`.wlcue`) är läsbar JSON. Mediefiler i samma mapp sparas med relativa sökvägar,
  så att hela mappen kan flyttas till en annan dator.

## Övergång och lager

I en ny visning tonar nästa cue över från den som spelar, på 1 sekund. Tiden och valet finns i **Window > Settings** och i menyn **Show**.

- **Bild** ersätter bild på samma utgång och i samma **lager**. Det som spelar i andra lager, till exempel en logga, ligger kvar.
- **Ljud-cuer** ersätter andra ljud-cuer. En bild stoppar alltså inte musiken, och musik stoppar inte en bild. Ljudet i en film följer filmen.
- Per cue, under **Basics > When it starts**: tona över, spela **ovanpå** eller **under** det som redan spelar i lagret, och en egen tid.
  Ljudeffekter ovanpå musik ska ha *Play together*, annars tonar musiken ut.
- **Crossfade to the next cue** (menyn Show, eller Window > Settings) stoppar även allt annat i samma cuelista, i alla lager och även ljud.
  Andra listor fortsätter. Cuer som är satta till att spela ovanpå, under eller tillsammans låter de andra vara. Bocken
  *Also fade out everything else in the same cue list* är avslagen i visningar från äldre versioner.
- Cuer i samma grupp, och cuer som startas av auto-continue utan väntetid, spelar tillsammans. Har de en väntetid emellan (ett bildspel) tonar de över.
- Tar en film slut mitt i övergången står dess sista bild kvar tills övergången är klar.
- Visningar som är sparade i en äldre version har övergången avslagen tills du slår på den, så att de går som förut.

## Virtuell utgång och mappning

En virtuell utgång är en egen bildyta, till exempel 3840x1080, som delas upp i områden. Varje område hamnar på en riktig utgång: skärm, NDI eller DeckLink.

1. Välj **New virtual output…** under **Picture > Output** på cuen. Den får ett område per utgång, sida vid sida, och mappningsfönstret öppnas.
   Fönstret finns också under **Window > Mapping**.
2. Till vänster syns hela bilden. Kryssa i vilka skärmar som ska vara med, och dra områdena eller deras hörn. De fäster mot varandra (Alt stänger av det).
3. Till höger syns var det valda området hamnar på sin skärm. Dra i de fyra hörnen för att rikta en projektor, eller använd *Fill*, *1:1*, *Rotate* och *Flip*.

- **+ Area** lägger till fler områden, även flera på samma skärm (till exempel till en LED-processor).
- **Blend overlaps** gör mjuka kanter där områden överlappar, för projektorer. Ställ in *gamma* så att skarven blir lika ljus som resten.
- **Screen delay** visar allt på en skärm upp till 500 ms senare, så att skärmar med olika fördröjning går lika. Lägg fördröjning på de snabba
  skärmarna. Förhandsvisningen är inte fördröjd. Finns också under **Window > Outputs**.
- **Test pattern** visar rutnät och en ram runt varje område, på alla skärmar.
- Cuer som ligger direkt på en skärm visas ovanpå den virtuella utgången. Flera virtuella utgångar kan dela på samma skärmar.

## Triggers

Fliken **Triggers** på varje cue. Det som startar cuen syns i cuelistan, och standby flyttas inte.

- **Key:** en tangent, ensam eller med Ctrl, Alt eller Skift. Gäller när WL Cue är det aktiva programmet. En bokstav som redan är ett kortkommando startar cuen i stället.
- **MIDI** (Windows och Mac): en not, en kontroll eller ett programbyte. Tryck **Learn** och sedan på knappen. MIDI-enheterna öppnas bara när någon cue använder MIDI.
- **Time of day:** klockslag och veckodagar. WL Cue måste vara igång med visningen öppen. Har datorn sovit startas inget i efterhand.
- **If it is already playing:** spela en gång till, gör inget, tona ut, stoppa direkt eller börja om. Kan också gälla när tangenten släpps.
- **When this cue starts:** stoppa andra cuer, eller sänk ljudet i dem så länge cuen spelar.

Tidskod (LTC och MTC) finns inte.

## NDI

Kräver NDI Runtime eller NDI Tools på datorn (gratis från [ndi.video](https://ndi.video)). Det följer inte med WL Cue.
På Mac letar WL Cue efter runtimen i `/usr/local/lib`, i NDI SDK och i programmen från NDI Tools.

- **Skicka:** Window > Outputs, kryssa i *NDI: Send* och välj namn och bildfrekvens. Ljudmixen följer med om *Send the audio mix* är på.
  Med *Transparent (alpha)* skickas bilden med alfakanal.
- **Ta emot:** gör en NDI-cue (Ctrl+0) och välj källa. Den fungerar som andra bild-cuer: lager, opacitet, placering, fades och ljudnivå.
  Källan kopplas upp redan när cuen ligger i standby. Tappas den visas sista bilden tills den kommer tillbaka.

## Key/fill via DeckLink

Kräver ett Blackmagic DeckLink- eller UltraStudio-kort och Blackmagics *Desktop Video* (version 12 eller senare).

1. Window > Outputs: välj kortet under *DeckLink* och videoformatet under *Format*.
2. Välj *Key*: **External** skickar fill och key på två kontakter, **Internal** lägger bilden över kortets insignal, **Off** skickar bara bilden.
3. Kortet börjar skicka en tom bild direkt, även när **Live** är av: genomskinlig med key/fill, annars bakgrundsfärgen. Så hoppar signalen aldrig till.
   Slå på **Live** (Ctrl+L) för att skicka cuerna. Statusraden under utgången säger om kortet spelar, eller varför inte.

- Behövs ingen skärm för utgången, välj *No screen*. Då ritas bilden i kortets takt.
- Kort med flera kontakter (t.ex. Duo 2 och Quad 2) behöver en profil med två kontakter per enhet för key/fill. Den väljs i Desktop Video Setup.
- **Premultiplied** eller **Straight** fill måste stämma med mixerns inställning. Fel val syns som mörk eller ljus kant runt mjuka kanter.
- Bilden är 8 bitar per färg. I sammanflätade format (1080i50) skickas hela bilder, 25 per sekund.

## Konvertering till WLC1

WLC1 avkodas på grafikkortet och spelar därför med mindre belastning på datorn. Motorn är samma som i WLC Batch Transcoder.

- Cuen går att spela med originalet hela tiden. När den nya filen är klar byter cuen till den. Spelar cuen just då fortsätter den med originalet.
- Den nya filen läggs bredvid originalet (`film_wlc1.mov`). Originalet ändras aldrig, och ingen befintlig fil skrivs över.
- Konverteringen körs som ett eget program med lägre prioritet, så att uppspelningen går först. Starta ändå helst inte en konvertering under en föreställning.
- **Window > Conversions** visar kön. Frågan stängs av och slås på i **Window > Settings**.

## Nedräkning i WL Timer

WL Cue svarar på samma frågor som QLab 5, så WL Timer (0.2.0 eller senare) behöver inte ändras.

1. Körs WL Timer på en annan dator: öppna **Window > Settings** i WL Cue och välj **The whole network** under *WL Timer countdown*.
2. Öppna **Preferences > QLab** i WL Timer och skriv in adressen och porten som WL Cue visar (porten är 53000). Lämna koden tom.
3. Slå på **On stage** i QLab-rutan.

- WL Timer följer video- och ljud-cuer från början. Stillbilder och NDI med bestämd längd räknas som video. Cuer i oändlig slinga räknas inte ner.
- Länken kan bara läsas. Den kan inte starta, stoppa eller ändra något. Den har inget lösenord.

## Flera datorer i samma visning

1. På datorn där du bygger och kör visningen: öppna **Window > Computers** och välj **Main computer**.
2. På de andra: öppna samma fönster, välj **Follow another computer** och tryck på huvuddatorns namn. Hittas den inte skriver du in adressen som huvuddatorn visar.
3. Tryck **Allow** på huvuddatorn. Det behövs bara första gången. Först då skickas visningen och filerna.
4. Välj på varje följare vilka utgångar den ska visa och på vilka skärmar, i **Window > Outputs**. Det sparas på den datorn. Stäng av **Enabled** på huvuddatorn för de utgångar som bara andra datorer ska visa.

- Allt ändras och startas på huvuddatorn: GO, stopp, paus, spolning och *Live on screens* gäller alla. En dator som kommer in mitt i en cue går in på rätt ställe.
- En stor bild över flera datorer: gör en virtuell utgång, och låt varje dator visa de utgångar som är dess egna.
- Följare spelar inget ljud. Försvinner huvuddatorn spelar de klart det som redan är igång, men inget nytt startar.
- **Reservdator:** kryssa i **Backup** för en av följarna på huvuddatorn. Försvinner huvuddatorn trycker du på **Take over now** i samma fönster på reservdatorn. Visningen går vidare
  där den är, med ljud, och de andra datorerna följer reservdatorn. Ljudet är borta en kort stund medan det läses in. Lever huvuddatorn frågar knappen en gång till, och huvuddatorn
  börjar då följa den nya. Osparade ändringar sparas först i mappen för filerna. Den gamla huvuddatorn blir reserv av sig själv, så att den kan ta tillbaka visningen. Reservdatorn behöver egna sladdar till skärmar och ljud, till exempel genom en bildväxlare.
- **Extra dator:** kryssa i **May edit** för en av följarna på huvuddatorn. I **Window > Computers** på den extra datorn väljer du sedan:
  - **Run the show:** GO, stopp och alla ändringar sker direkt på huvuddatorn.
  - **Prepare without showing:** du arbetar i en egen kopia och kan provspela med ljud. Inget syns förrän du trycker **Send … changes**. Ändras visningen på huvuddatorn
    under tiden trycker du **Get the changes**, och det du har förberett finns kvar. Stängs programmet ligger det förberedda kvar till nästa gång.
  - Nya filer skickas till huvuddatorn först, och sedan läggs cuerna in. Har två ändrat samma sak på samma cue gäller den som kom sist. Ctrl+Z på huvuddatorn tar bort det som skickades.
  - En dator som är Backup kan styra, men inte förbereda.
- Alla datorer måste ha samma version av WL Cue.
- Filerna hamnar i `Movies/WL Cue` på Mac och `Videos\WL Cue` på Windows. En avbruten fil fortsätter där den slutade. Medan något spelar skickas filer långsamt.
- Använd nätverkskabel, inte wifi. Porten är 4880 (TCP och UDP), och brandväggen på huvuddatorn måste släppa in WL Cue. Visningen skickas inte krypterad, så använd ett nät du litar på.
- Skärmar på olika datorer byter inte bild i exakt samma ögonblick utan genlock. Det kan skilja upp till en bildruta.

## Companion och Stream Deck

WL Cue har en egen modul för [Bitfocus Companion](https://bitfocus.io/companion) (4.0 eller senare): GO, standby, stopp, paus, tid kvar,
ljudnivå, utgångar och en knapp för varje cue. Knapparna visar vad som spelar.

1. Öppna Companion på datorn där Companion körs. Gå till **Modules › Import module package** och välj `widelane-wlcue-1.1.0.tgz`. Packa inte upp den.
2. Körs Companion på en annan dator: öppna **Window > Settings** i WL Cue och välj **The whole network** under *Bitfocus Companion*. Från början får bara samma dator styra.
3. Lägg till **Widelane: WL Cue** under **Connections** och skriv in adressen och porten som WL Cue visar (porten är 4873).
4. Dra ut knappar från **Buttons › Presets › WL Cue**.

- Länken har inget lösenord. Välj *The whole network* bara på ett nätverk du litar på.
- Flera cuelistor (WL Cue 0.5.1 och modul 1.1.0 eller senare): varje lista har egna knappar för att visa den, GO, paus, tid kvar och stopp. GO i en lista
  byter inte vilken lista som visas. Finns samma nummer i två listor skrivs listans namn först, till exempel `Walk-in/3`.
- Cue-knapparna följer cuens **nummer**. Numrerar du om cuerna startar knappen den cue som nu har numret.
- Inställningen hör till datorn och ändras inte när du öppnar en annan arbetsfil.

## Kortkommandon

På Mac är det Cmd i stället för Ctrl, och Option i stället för Alt. Samma arbetsfil fungerar på båda.

| Tangent | Gör |
|---|---|
| Mellanslag | GO |
| Esc | Stoppa allt (tona ut), två gånger = direkt |
| P | Pausa / fortsätt allt |
| S | Stoppa vald cue (tona ut), två gånger = direkt |
| V | Starta vald cue utan att flytta standby |
| Skift+P | Pausa / fortsätt vald cue |
| Home / End | Standby till första / sista cuen |
| N / Q / O | Skriv nummer / namn / anteckningar |
| E / D / W | Skriv pre-wait / längd / post-wait |
| C | Byt hur cuen fortsätter |
| Upp / Ned | Flytta standby |
| Ctrl+Upp / Ctrl+Ned | Flytta vald cue |
| Ctrl+1 … Ctrl+9 | Ny Video, Ljud, Bild, Text, Fade, Stopp, Grupp, Vänta, Anteckning |
| Ctrl+0 | Ny NDI-cue |
| Ctrl+Vänster / Ctrl+Höger | Föregående / nästa cuelista |
| Skift+klick / Ctrl+klick / Ctrl+A | Markera flera / en till / alla |
| Ctrl+C / Ctrl+V | Kopiera / klistra in cuer |
| Ctrl+D / Ctrl+G / Del | Duplicera / lägg i grupp / ta bort |
| Ctrl+L | Utgångar live på skärmarna |
| Ctrl+Shift+P | Prestandarutan |

## Bygga själv

Windows byggs av `.github/workflows/windows.yml` (MSYS2 CLANG64) och paketeras med `scripts/package_windows.py`.
Mac byggs lokalt med Homebrew (`brew install cmake ffmpeg sdl2-compat`) och kommandona för Linux nedan. `python3 scripts/package_mac.py` gör en fristående
`build-release/paket/WL-Cue-<version>-mac-arm64.dmg` med alla bibliotek. Den uppgraderar inget i Homebrew.
Codec-koden hämtas från `widelane-codec-source` vid bygget, låst till en viss version (`WLCUE_CODEC_TAG` i `CMakeLists.txt`).

På Linux (för utveckling):

```bash
sudo apt install cmake ninja-build pkg-config libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libsdl2-dev   # FFmpeg 8 eller senare
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Självtest utan användare: `"WL Cue" --selftest show.wlcue --seconds 20 --shot bild.ppm`. Det trycker GO var tredje sekund,
skriver mätvärden varje sekund och avslutar med kod 0 om allt spelade utan fel.
`ctest --test-dir build` kör även DeckLink-koden mot ett låtsat kort (Linux och Mac), MIDI genom en virtuell enhet (Mac) och NDI mot den riktiga runtimen om den finns
(`NDI_RUNTIME_DIR_V6` pekar ut mappen).
`tests/make_selftest.py <mapp> <ut.wlcue>` gör en sådan arbetsfil av en mapp med testfiler.

`wlcue-convert-test "WL Cue" <film> <tom mapp>` testar konverteringen. `WLCUE_APP=<programmet> node --test tests/countdown.test.js` testar
nedräkningen, och med `WLTIMER_SRC=<wl-timer>/src/main` även mot WL Timers egen kod.

`python3 tests/mapping_test.py "WL Cue" <tom mapp>` fotograferar en virtuell utgång.
`python3 tests/sync_test.py "WL Cue" <tom mapp>` kör en huvuddator och tre följare på samma dator och mäter skillnaden.
`python3 tests/wall_test.py "WL Cue" <tom mapp>` delar en stor bild på två datorer med överlapp och kontrollerar att ljuset går ihop.
`python3 tests/takeover_test.py "WL Cue" <tom mapp> ffmpeg [alive]` låter en reservdator ta över mitt i en film.
`python3 tests/crossfade_test.py "WL Cue" <tom mapp>` fotograferar en övergång mitt i och kontrollerar färgerna.
`--selftest <visning> --seconds <s> --script <fil>` styr mus och tangenter från en fil, för att prova gränssnittet (se `App::Step` i `src/app.h`).

Companion-modulen ligger i `companion-module/`: `npm install`, `npm test`, `npm run package`.
`WLCUE_APP=<programmet> node --test test/app.test.js` startar WL Cue och styr det med modulens egen kod.

## Licens

WL Cue är fri programvara under GNU GPL, version 3 eller senare (se `LICENSE`), eftersom det innehåller FFmpeg med x264 och x265.
Källkoden till varje publicerad version finns i `wl-cue-source`.

NDI® är ett registrerat varumärke som tillhör Vizrt NDI AB.
