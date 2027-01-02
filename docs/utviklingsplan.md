# Gjallar: arkitektur, test og utviklingsplan

Bygger på [forundersøkelsen](forundersokelse.md). Monitor mode, injeksjon og vanlig Wi-Fi er skrevet og testet mot et simulert adapter. På et ekte adapter er monitor mode, injeksjon og tilkobling med passord prøvd, men ikke hastighet.

## 1. Mål for versjon 1

Rekkefølgen er prioriteringen.

1. **Fangst** på 2,4 og 5 GHz med riktig kanal, signalstyrke og tidsstempel.
2. **Injeksjon** med hastighet og sekvensnummer valgt av verktøyet.
3. **Raske kanalbytter** gjennom vanlige Linux-kommandoer.
4. **Stabil drift** med kontrollert gjenoppretting etter feil.
5. **Vanlig Wi-Fi** med WPA2 og WPA3 på nivå med rtw88.

Utenfor versjon 1: aksesspunkt, Wi-Fi Direct, Bluetooth-samspill, strømsparing og flere brikker.

Støttede kjerner: 6.18 og nyere.

## 2. Arkitektur

```
Verktøy: airodump-ng, aireplay-ng, Wireshark, iw, NetworkManager
                          |
              Linux: cfg80211 / mac80211
                          |
  +---------------- gjallar.ko ----------------+
  | Grensesnitt   mac80211, kanaler, statistikk |
  | Kjerne        mottak, sending, gjenoppretting|
  | Brikke        RTL8822B: oppstart, radio     |
  | Buss          USB: registre, dataoverføring |
  +---------------------------------------------+
                          |
                   T3U Plus og firmware
```

Viktige valg:

- **Bygg på mac80211.** Kjernen håndterer tilkobling og WPA. Det gir mindre kode og mindre angrepsflate enn i 88x2bu.
- **Hvert monitor-grensesnitt har sin egen kanal.** Den blir beholdt når et vanlig grensesnitt åpnes. Radioen kan bare være på én kanal, så den første brukeren beholder kanalen, og den neste får svaret «opptatt».
- **To veier for kanalbytte.** En full og trygg vei brukes ved oppstart og feil. En rask vei bruker lagrede registerverdier eller firmware.
- **Riktig merking ved bytte.** Pakker som kan ha kommet fra forrige kanal, merkes riktig eller forkastes og telles.
- **Synlige tellere.** Tapte pakker, USB-feil og omstarter kan leses av brukeren.
- **All data fra adapteret er upålitelig.** Lengder og verdier kontrolleres i én egen tolk, som også kan bygges som vanlig program og fuzzes.
- **Klar for flere brikker, men ikke mer enn nødvendig.** Brikkekoden ligger bak et lite grensesnitt. Det utvides først når brikke nummer to er i bruk.

Mappestruktur:

```
gjallar/
  docs/      dokumentasjon og målerapporter
  src/       driveren
  tools/     tabellgenerator og statisk kontroll
  tests/     enhetstester, fuzzing og maskinvaretester
```

## 3. Testoppsett

| Utstyr | Rolle |
|---|---|
| Linux-maskin (arm64) | Skrive kode, bygge og kjøre statisk analyse |
| Engangs-VM-er | Laste uferdig driver mot et simulert adapter og tåle krasj |
| Linux-maskin med en annen kjerne | Bygge mot flere kjerner, senere teste med ekte adapter |
| Raspberry Pi 5 | Alle endelige målinger |
| Uavhengig Wi-Fi-mottaker | Kontroll av injiserte pakker |
| Ruter med låst kanal | Kjent signalkilde og hastighetstest |

### Slik måler vi

- Samme adapter, USB-port, kjerne, plassering og ruter for alle drivere.
- Driverne testes vekselvis, for eksempel A-B-B-A, så støy i lufta rammer likt.
- Minst ti runder per måling. Vi oppgir median, p99 og usikkerhet.
- Injiserte pakker får løpenummer. Mottakeren viser hva som kom på lufta, og hvor lenge radioen var taus ved kanalbytte.
- Rådata og skript publiseres, slik at andre kan gjenta målingen.

Vi sammenligner med rtw88, 88x2bu og devourer.

### Krav til versjon 1

| Måling | Krav |
|---|---|
| Kanalbytte i samme bånd, tid uten radio | p99 under 5 ms |
| Injeksjon | Riktig hastighet og sekvensnummer på alle kontrollerte pakker |
| Injiserte pakker på lufta | Ikke færre enn beste kjernedriver |
| Fangst av kjente pakker | Ikke færre enn beste kjernedriver |
| Kanalmerking under hopping | Ingen feilmerkede pakker i testen |
| Langtidstest | 24 timer med hopping uten heng |
| Robusthet | 100 til- og frakoblinger og 1000 opp/ned uten feil |
| Nedlasting og opplasting | Minst 95 % av rtw88 |
| CPU | Ikke høyere enn rtw88 ved samme trafikk |
| Minnefeil og låsefeil | Ingen funn i KASAN, kmemleak eller lockdep |

Kravene kan justeres etter grunnmålingen, men ikke etter at vi har sett resultatene for Gjallar.

### Krav mot devourer

Målet er at Gjallar skal være bedre enn devourer for monitor mode. devourer måles med sin raskeste metode, på samme T3U Plus og Pi 5.

| Område | Krav |
|---|---|
| Kanalbytte i samme bånd | Lavere p99 enn devourer |
| Fangst av kjente pakker | Ikke færre enn devourer |
| Injiserte pakker på lufta | Ikke færre enn devourer |
| Vanlige verktøy | airodump-ng, aireplay-ng og Wireshark virker uendret på et vanlig monitor-grensesnitt |
| Vanlig Wi-Fi | WPA2 og WPA3 gjennom NetworkManager |

- devourer-prosjektet har selv målt p99 på omtrent 5 ms med en T3U. Derfor er 5 ms alene ikke nok til å vinne.
- Vi sier bare at Gjallar er bedre på de punktene målingene viser det.

### Feil- og sikkerhetstesting

- Fuzzing av tolken for data fra adapteret.
- Test med ødelagte lengder, avbrutt USB og manglende firmwaresvar.
- Egen testkjerne med KASAN og lockdep. Vanlige distribusjonskjerner har ikke disse slått på.
- Kontroll med `sparse`, `checkpatch` og kompilatoradvarsler for hver endring.

Injeksjon testes bare mot eget utstyr. Driveren skal følge landets kanal- og effektgrenser.

## 4. Milepæler

### Uten adapter

| | Innhold | Status |
|---|---|---|
| **U1** | Tolk for mottatte data og fabrikkdata, med enhetstester og fuzzing | Ferdig |
| **U2** | Kjernemodul som finner adapteret, slår brikken på og av og leser fabrikkdata | Ferdig mot simulert adapter |
| **U3** | Generator for radiotabeller | Ferdig, resultatet stemmer med kilden i Linux |
| **U4** | Sendebeskrivelse med hastighet og sekvensnummer fra verktøyet | Ferdig |
| **U5** | Lasting av firmware mot simulert adapter | Ferdig, samme steg som rtw88 |
| **U6** | Starte radioen, velge kanal og sette sendeeffekt | Ferdig mot simulert adapter, samme registerverdier som rtw88 på 13 kanaloppsett |
| **U7** | Monitor-grensesnitt i Linux med mottak og injeksjon | Ferdig mot simulert adapter |
| **U8** | Kalibrering i firmware (IQK), automatisk forsterkning og justering for temperatur | Ferdig mot simulert adapter |
| **U9** | Vanlig Wi-Fi: tilkobling, kryptering i brikken, valg av hastighet og samling av pakker | Ferdig mot simulert adapter, med WPA2 på 2,4 GHz og WPA3 på 5 GHz |

Det simulerte adapteret bygger på vår forståelse av brikken. Det viser at driveren gjør det vi mener er riktig, og at den tåler feil. Det viser ikke at radioen virker. Alt som skrives og sendes under oppstart, sammenlignes derfor også med rtw88.

### Hva testene viser så langt

- Et kanalbytte bruker omtrent halvparten så mange USB-overføringer som i rtw88 (46–114 mot 216–279). Driveren husker hva som står i radioregistrene, og skriver bare det som endres. Tiden på lufta er ikke målt.
- Ingen pakker ble merket med feil kanal under hopping. Pakker som driveren ikke kan plassere sikkert, forkastes og telles.
- Injiserte pakker kom uendret og i riktig rekkefølge, og gikk ut på kanalen de ble sendt på.
- Driveren startet adapteret igjen etter at brikken mistet tilstanden sin, og etter at USB hang.
- Monitor-grensesnittet beholder kanalen når `wlan0` åpnes, og kan bytte kanal mens `wlan0` er oppe uten tilkobling. En tilkobling mister ikke kanalen sin til et monitor-grensesnitt, og omvendt.
- Når et USB-endepunkt stopper, nullstiller driveren det og fortsetter uten omstart. Det gjelder alle fire endepunktene, også under innlogging og lasting av firmware. Hjelper ikke 50 forsøk, startes adapteret på nytt.
- Registrene og meldingene til firmware er like som i rtw88 under en WPA2- og en WPA3-tilkobling, bortsett fra forskjellene som er begrunnet i testen.
- Filer kom uendret fram begge veier, og alle pakker med CCMP ble kryptert og dekryptert i brikken.
- En tilkobling tålte nye nøkler, skanning, temperaturendring og krasj i brikken. Etter frakobling og avlasting midt i trafikken virket adapteret igjen.
- En tilkobling med overføring av 2 MB brukte omtrent en tredel så mange registeroverføringer som i rtw88 (rundt 5 600 mot 16 300). Selve filoverføringen tok like lang tid, fordi simulatoren er flaskehalsen.
- Forskjellene fra rtw88 som testen godtar, står med begrunnelse i `tests/vm/init.sh`.
- Under stor belastning meldte kjernen én gang om bruk av frigjort minne i `mac80211_hwsim`, den simulerte ruteren i Linux. Funksjonen leser lengden på en pakke etter at en annen tråd kan ha frigjort den. Gjallar er ikke involvert, og testen hopper bare over akkurat den meldingen.
- Hele testsettet besto 29. desember 2026: 240 kontroller i 31 grupper. Tre kjøringer tidligere samme dag hadde to feil hver. Fem av dem skyldtes testene selv, som ikke tålte uheldige sammentreff eller at maskinen var treg, og er rettet. Den sjette står under [Uavklart](#uavklart).

### Første resultater på ekte adapter

28. desember 2026, T3U Plus i USB 2, lånt ut til en engangs-VM. Tider herfra sier ikke noe om hvor rask driveren er på en vanlig maskin.

- Firmware startet, fabrikkdataene ble lest, og kalibreringen (IQK) lyktes på omtrent 40 ms. Adapteret har radiotype 3 og brikkeversjon D.
- Gjallar hørte omtrent like mange beacons som rtw88 på 3 sekunder: 86 mot 88 på kanal 6, 179 mot 189 på kanal 11, 30 mot 30 på kanal 36 og 53 mot 55 på kanal 100. Målingene er gjort etter hverandre, og bare én gang.
- Den første kjøringen avdekket en feil som simulatoren ikke kunne vise, og som rtw88 også har: Radioen ble døv etter omtrent hvert tredje bytte på 2,4 GHz. Årsaken og målingene står i [forundersøkelsen](forundersokelse.md#hvorfor-mottaket-på-24-ghz-blir-borte). Den er rettet i Gjallar.
- Ingen USB-feil, ødelagte pakker eller uventede omstarter i noen av prøvene.
- Under ti minutter sammenhengende lytting, fem på hver av to kanaler, kom det 91 284 pakker. Ingen teller for feil økte, og mottaket ble ikke dårligere over tid. På kanal 36 hørte Gjallar rundt 95 av 98 beacons fra eget nett per 10 sekunder.
- Begge drivere hørte like mye fra eget nett da de ble målt rett etter hverandre, to ganger: 6,2 og 6,9 beacons per sekund mot 6,1 og 6,2 med rtw88 på kanal 11, og 9,1 og 9,4 mot 9,1 og 8,8 på kanal 36.

**Kanalbytte**

| Bytte mellom åtte kanaloppsett på begge bånd i 40 sekunder | rtw88 | Gjallar |
|---|---|---|
| Beacons merket med feil kanal | 40 av 705 | 0 av 1 217 |
| Omstillinger av radioen per kanalbytte | Ikke målt | 1 |

- Når et monitor-grensesnitt bytter kanal, ber mac80211 først om standardkanalen. Gjallar stilte seg innom den hver gang, og brukte dobbelt så lang tid som nødvendig. Nå venter driveren et øyeblikk og ser om det kommer en ny kanal. Er `wlan0` oppe, gjør den fortsatt som før, for da kan ønsket være ekte.

**Injeksjon**

Vi sendte prøveforespørsler til eget nett, 20 med hver hastighet, og lyttet etter bekreftelsene (ACK) fra ruteren. En ACK sendes aldri raskere enn pakken den svarer på, så den viser omtrent hvilken hastighet ruteren mottok.

- Gjallar brukte hastigheten vi ba om, fra 1 Mbit/s til HT på 2,4 GHz og fra 6 Mbit/s til HT på 5 GHz. Med rtw88 kom alle ACK-ene på 2,4 GHz med 1 Mbit/s, uansett hva vi ba om.
- Alle 1 220 pakkene fikk en rapport fra brikken. Vi ba om inntil fire forsøk per pakke, og snittet holdt seg under det i alle seriene.
- På 5 GHz ble 197 av 200 pakker bekreftet, også når radioen sto på 80 MHz.
- På 2,4 GHz gikk noen hastigheter dårligere enn andre. En midlertidig endret rtw88 med samme hastighet og samme grense for antall forsøk ga omtrent det samme, så dette ser ut til å skyldes forholdene:

| Bekreftet av 60 på kanal 11 | rtw88, endret | Gjallar |
|---|---|---|
| 1 Mbit/s | 59 | 60 |
| 5,5 Mbit/s | 41 | 49 |
| 11 Mbit/s | 29 | 32 |
| 6 Mbit/s | 56 | 59 |
| 54 Mbit/s | 52 | 55 |
| HT MCS 0, lang / kort pause mellom symbolene | 59 / 30 | 59 / 29 |
| HT MCS 4, lang / kort pause | 55 / 41 | 55 / 32 |
| HT MCS 7, lang / kort pause | 45 / 27 | 44 / 44 |

- Ingen uavhengig mottaker har kontrollert sekvensnummer og varighet ennå.

**Start, stopp og gjenoppretting**

- Etter 8 ganger opp og ned, en omstart under mottak, 2 løsrivelser under mottak og 3 omlastinger hørte adapteret naboene igjen på første forsøk, 15 av 15 ganger.

**Vanlig Wi-Fi**

- Gjallar autentiserte seg hos ruteren på første forsøk på begge bånd.
- Full tilkobling til et hjemmenett med passord lyktes tre av tre ganger, på 3,5 til 3,8 sekunder i den virtuelle maskinen. Adapteret valgte kanal 36 med 80 MHz, og fikk adresse fra ruteren hver gang.
- Ingen av 300 pinger til ruteren gikk tapt, heller ikke rett etter et søk eller med et monitor-grensesnitt ved siden av. Forbindelsen ble ikke brutt.
- Prøven kjøres med `tests/vm/connect.sh <nettnavn>`, som spør etter passordet selv. Hastighet er ikke målt.
- Et søk fant 44 nett i snitt med Gjallar på 3,5 sekunder, og 50 med rtw88 på 6,7 sekunder. Da Gjallar fikk bruke like lang tid per kanal, fant den 62. Tallene er snitt av åtte søk.

**Feil i signalstyrken**

- Noen få pakker ble vist med 0 dBm. Brikken svarer av og til `0xff`, som betyr at styrken ikke ble målt. Slike pakker leveres nå uten signalstyrke, og teller ikke med når driveren følger signalet fra ruteren.

### På en Raspberry Pi 5

2. januar 2027, samme adapter i USB 2, Linux 6.18. Første gang uten virtuell maskin. Driverne ble målt annenhver gang med `tests/radio/run.sh`, og utskriftene ligger i [malinger/pi5-usb2](malinger/pi5-usb2).

| | rtw88 | Gjallar |
|---|---|---|
| Døv etter et kanalbytte | 3 av 48 | 0 av 48 |
| Beacons merket med feil kanal | 72 av 950 | 0 av 1 035 |
| Kanalbytte på 2,4 GHz, median / p99 | 85,5 / 101,6 ms | 13,1 / 13,6 ms |
| Kanalbytte på 5 GHz, median / p99 | 84,0 / 100,1 ms | 12,7 / 13,5 ms |
| Bytte mellom båndene, median / p99 | 84,0 / 99,8 ms | 18,7 / 19,8 ms |

- Kravet på 5 ms er ikke nådd. Selve byttet tar 4,5 ms. Er sendeeffekten ulik på de to kanalene, skrives den på nytt for alle hastigheter, og det tar 8 ms til.
- Begge drivere godtok alle de 38 tillatte kanalene og hørte omtrent like mye. På 18 av dem var det nesten ingen trafikk, så der er ikke mottaket bekreftet.
- Fire minutter hopping over alle kanalene ga ingen låsinger, omstarter eller USB-feil. Lengre drift er ikke prøvd.
- Et sterkt nett på kanal 36 høres svakt på kanal 52, også med rtw88 og uten kanalbytte. Det ser ut som feil merking, men er det ikke.
- Gjallar sendte med hastigheten vi ba om. Med rtw88 kom alle ACK-ene med 1 Mbit/s på 2,4 GHz og 6 Mbit/s på 5 GHz.

### USB 3 på ekte adapter

29. desember 2026, samme adapter og engangs-VM, 5000 Mbit/s.

- Driveren ba adapteret om å bytte til USB 3, og det kom tilbake i USB 3. I den virtuelle maskinen måtte det kobles til på nytt for hånd.
- Adapteret forsvant før det bekreftet den siste skrivingen. Driveren meldte det som en feil (`-71`), selv om byttet virket. Det er rettet og kontrollert på ekte adapter, og simulatoren etterligner det nå.
- Radioen godtok alle 124 lovlige kombinasjoner av kanal og bredde i Norge, 20, 40 og 80 MHz på begge bånd. Den hørte noen på 85 av dem. På resten var det stille, og det sier ikke om mottaket virker der.
- Ingen av 72 besøk var døve (56 på 2,4 GHz og 16 på 5 GHz).
- Under hopping med 168 bytter ble 0 av 580 beacons merket med feil kanal.
- Alle 280 injiserte pakker fikk en rapport. På 5 GHz med 80 MHz ble 99 av 100 bekreftet med hastighetene som finnes på båndet. På 2,4 GHz ble 78 av 140 bekreftet, og det varierte mye med hastigheten, som i USB 2.
- Etter opp og ned, omstart, løsrivelse og omlasting hørte adapteret naboene igjen på første forsøk, 15 av 15 ganger.
- Fire minutter sammenhengende lytting ga 23 048 pakker uten feil i noen teller. På kanal 36 kom 93 til 98 beacons fra eget nett per 10 sekunder.
- På kanal 11 varierte eget nett mye, fra 2 til 76 beacons per 10 sekunder, med et signal på rundt -68 dBm. rtw88 hørte ikke mer da den ble målt rett etterpå: 87 til 107 beacons fra alle nett på 5 sekunder, mot 88 til 140 med Gjallar. Brikken meldte om flere falske treff enn i de fleste målingene i USB 2. Det skyldes trolig USB 3, se neste punkt.
- USB 3 forstyrrer mottaket på 2,4 GHz. Med adapteret på samme sted nær ruteren, rett etter hverandre, hørte det 187 til 234 pakker på kanal 11 per 6 sekunder i USB 3, mot 645 til 735 i USB 2. Beacons falt fra 253–317 til 117–138, og de falske treffene ble to til fem ganger så mange. På kanal 36 var det ingen forskjell. Til opptak på 2,4 GHz er USB 2 best (`usb3=0`).
- Automatisk forsterkning hørte mer enn en fast, følsom verdi på kanal 11: 2 420 mot 2 082 pakker, og flest i alle sju rundene. Den beholdes i monitor mode.
- Full tilkobling med passord lyktes tre av tre ganger, på 3,5 til 3,7 sekunder, med 866,7 Mbit/s på lufta og 0 av 200 pinger tapt. Under full trafikk låste mottaket seg, se under.
- Hastighet er ikke målt.

### Mottaket låser seg i USB 3

Funnet og rettet 29. desember 2026. Etter full opplasting forsvant nettet og kom ikke tilbake, uten at en eneste USB-overføring hadde feilet.

**Hva som skjer**

- Brikken slutter å flytte mottatte pakker fra sitt eget minne til USB. Register `0x0284` viser at 18 til 44 pakker venter og at flyttingen ikke er ferdig, og tallet endrer seg ikke mer.
- Radioen hører fortsatt, brikken sender fortsatt, og alle USB-buffere hos driveren er ledige. Rapportene om sendte pakker går samme vei som mottatte pakker, så de uteblir også.
- Å nullstille USB-endepunktet hjelper ikke. Å slå brikken av og på hjelper, og det gjør også å skru mottaksdelen av og på med bit 3 i `REG_CR`. Da kommer pakkene som ventet.
- Rett før og etter en låsing kan pakker være ødelagt, med de samme åtte bytene om og om igjen. Brikken har da allerede kontrollert dem og sier at de er i orden.
- rtw88 har samme feil. Med 32 pinger på 1 400 byte underveis om gangen døde mottaket 4 av 4 ganger innen 6 sekunder, og kom ikke tilbake. rtw88 meldte `failed to get tx report from firmware`, som i [sak 430](https://github.com/lwfinger/rtw88/issues/430).
- Det skjer også i monitor mode på 2,4 GHz når ødelagte pakker tas med (`flags fcsfail`). På kanal 11 ble rtw88 døv innen få sekunder i 4 av 4 kjøringer, og et kanalbytte hjalp ikke. Registeret viste den samme låsingen, og den samme biten i `REG_CR` fikk rtw88 til å høre igjen en kort stund. Gjallar hørte hele veien i 2 av 2 kjøringer, med 12 og 13 låsinger som ble løst opp. Uten ødelagte pakker hørte begge driverne normalt.

**Hva driveren gjør**

- Kommer det ingen overføringer på 50 ms, spør den brikken om det venter pakker der. Gjør det det to ganger på rad, skrur den mottaksdelen av og på. Hjelper ikke det etter seks forsøk, starter den adapteret på nytt.
- Den regner etter kontrollsummen på alle pakker som brikken ikke har dekryptert, og forkaster dem som ikke stemmer. På kanal 36 var den enig med brikken om alle pakkene, over 3 300.
- `rx_jams` teller låsingene, og `rx_corrupt` pakkene som er forkastet.

**Resultat med samme adapter**

| Trafikk begge veier i USB 3 | Mottaket overlevde |
|---|---|
| rtw88 | 0 av 4 |
| Gjallar uten rettelsen | 2 av 27, medregnet prøvene med andre innstillinger |
| Gjallar med rettelsen | 33 av 33 |

Den lange prøven tok fire runder med tre tilkoblinger, pinger, 15 sekunder full opplasting og 15 sekunder begge veier. Mottaket låste seg 72 ganger, og forbindelsen ble aldri brutt.

**Det vi ikke vet**

- Hva som utløser låsingen inne i brikken. Den kommer 1 til 2 ganger i sekundet med trafikk begge veier, og sjelden med bare opplasting.
- Disse innstillingene ble prøvd uten at det hjalp: samling av mottatte pakker av, mindre og med annen ventetid, annen størrelse på USB-bolkene, ingen deling mellom pakker og meldinger, biten i `0xFE5B` av, kortere A-MPDU fra ruteren, ingen rapporter, ingen registerlesing under trafikken, og å ta imot alle pakker i stedet for å la brikken forkaste noen.
- Om det skjer like ofte uten en virtuell maskin, og om det skjer i USB 2.
- Pakker som brikken har dekryptert, kan ikke kontrolleres slik. Noen få av dem slipper derfor ødelagt gjennom, og må stoppes av kontrollsummen i TCP eller UDP. Vi så 34 på rundt 184 000 pakker, før sjekken kom.

### Kjente feil i rtw88, prøvd på begge drivere

Alt er prøvd mot det samme simulerte adapteret på Kali-kjernen.

| Feil | rtw88 | Gjallar |
|---|---|---|
| Kanalbytte mens `wlan0` er oppe | Svarer at det gikk bra, men radioen flytter seg ikke | Radioen flytter seg |
| Hastighet ved injeksjon (1, 6 og 54 Mbit/s og HT) | Alltid 6 Mbit/s | Riktig |
| Feil kanalmerking under hopping | 395 av 1 811 pakker | 0 av 1 308 pakker |
| Et USB-endepunkt stopper | Trafikken kommer ikke tilbake | Fortsetter etter en nullstilling |
| Registeroverføringer på 15 s uten trafikk | 383 og 400 | 111 og 125 |
| Nedlasting av 24 MB på 5 GHz | Ingen stopp | Ingen stopp |

- Gjallar forkaster pakker som kommer akkurat under et kanalbytte og ikke kan plasseres sikkert. De telles. I samme test rakk Gjallar 54 kanalbytter og rtw88 30.
- Den manglende biten for USB 3 gjaldt også Gjallar og er rettet. På ekte adapter gjorde den ingen forskjell for låsingen i USB 3.
- CPU-bruken var omtrent lik ved nedlasting: samlet 3 % lavere med Gjallar i tre parvise runder på 12 MB, men 9 % høyere i én runde på 24 MB. Forskjellen er mindre enn variasjonen mellom rundene. Simuleringen bruker også CPU selv, så dette må måles på en vanlig maskin.
- På vanlige kjerner svarer kjernen selv «opptatt» på et kanalbytte mens `wlan0` er oppe. Det kan ikke en driver endre. Monitor-grensesnittet beholder likevel kanalen det har.

### Uavklart

- Testen med 40 raske til- og frakoblinger (`replug`) stoppet helt én gang 24. desember 2026. Den har ikke stoppet igjen på omtrent 1 400 nye frakoblinger. Årsaken er ukjent, og den kan ligge i driveren, i det simulerte adapteret eller i den virtuelle maskinen. Hvis en test henger, skriver den nå ut hva alle programmene venter på.
- En WPA3-tilkobling mot den simulerte ruteren falt ut én gang 29. desember 2026, og kom tilbake av seg selv. Maskinen var tregere enn vanlig da. Det har ikke skjedd igjen på over 20 nye tilkoblinger under samme belastning. Årsaken er ukjent. Skjer det igjen, skriver testen nå ut loggene fra begge sider.
- På kanal 11 mangler ACK-en på omtrent halvparten av HT-pakkene med kort pause mellom symbolene (71 av 150 kom), men ruteren svarer på dem. Med lang pause kom alle 150. Det er bare prøvd mot én ruter.
- Under hopping på en Pi 5 ble én beacon fra kanal 100 merket med kanal 44. Ikke forklart.

### Må kontrolleres på ekte adapter

**Radio og mottak**

- Hvilket kanalnummer oppgir brikken på 40 og 80 MHz, midten eller hovedkanalen? Driveren godtar begge.
- Hvor lenge etter et kanalbytte kan det komme pakker fra forrige kanal? Driveren regner med inntil 10 ms. Ingen av 1 217 beacons under hopping ble feilmerket.
- Gir den automatiske forsterkningen best mottak i monitor mode også på andre steder og kanaler? På kanal 11 slo den en fast verdi.
- Er sendeeffekten stabil når adapteret blir varmt?
- Hvilke verdier for samling av mottatte pakker gir lite tap og kort forsinkelse?

**Sending**

- Sender brikken sekvensnummer og varighet uendret, også for kontrollpakker som ACK og CTS?
- Følger brikken antall forsøk som verktøyet ber om? Brikken rapporterer det selv, men ingen uavhengig mottaker har telt.
- Er alle pakker virkelig sendt når brikken sier at køen er tom? Det avgjør om et kanalbytte kan skje.

**Vanlig Wi-Fi**

- Velger firmware gode hastigheter? Meldingen om hvilke hastigheter ruteren støtter, er lik den fra rtw88, men svaret fra firmware er simulert.
- Samler brikken pakker til A-MPDU, og hvor nær rtw88 kommer hastigheten?
- Kobler adapteret til gjennom NetworkManager, og holder det forbindelsen over tid? Med wpa_supplicant virker det i en kort prøve.
- Stemmer kryptering og dekryptering i brikken med ekte rutere, også når ruteren bytter nøkkel?

**USB og drift**

- Virker byttet til USB 3 uten hjelp på en vanlig maskin?
- Hvor ofte låser mottaket seg i USB 3 uten en virtuell maskin, og hva koster det i hastighet? `rx_jams` teller.
- Holder opplasting i USB 3 i flere timer? `usb_resets` viser hvor ofte et endepunkt er nullstilt, og bør stå på 0.
- Stopper lange nedlastinger på 5 GHz, og kommer det tidsavbrudd fra firmware?
- Endrer brikken selv noen av radioregistrene som driveren husker?
- Hvor lang tid tar oppstarten, og hvor mye kan den kortes ned?
- Hva skjer ved hvile og oppvåkning av maskinen?

### Med adapter

| | Innhold | Ferdig når |
|---|---|---|
| **M0** | Grunnmåling av rtw88, 88x2bu og devourer, og forsøk på å gjenskape låsingen | Vi har tall fra Pi 5 og et skript som kan gjenta dem |
| **Stopp 1** | Er hullet fortsatt reelt? | Du har godkjent å gå videre |
| **M1** | U2 på ekte adapter: lese brikkeversjon og radiovariant | Driveren kan lastes, leses fra og fjernes trygt. **Ferdig i engangs-VM.** |
| **M2** | Laste firmware og starte brikken | Oppstarten samsvarer med USB-loggen fra rtw88. **Virker i engangs-VM**, loggen er bare sammenlignet mot simulert adapter. |
| **M3** | Fangst i monitor mode | Wireshark viser riktige pakker på begge bånd. **Fangst virker i engangs-VM**, Wireshark er ikke prøvd. |
| **M4** | Raske kanalbytter og riktig kanalmerking | Kravet på 5 ms er målt. **Merkingen er riktig.** Tiden er 13 ms på en Pi 5, og må ned. |
| **M5** | Injeksjon og sendebekreftelse | En uavhengig mottaker bekrefter hastighet og sekvensnummer |
| **Stopp 2** | Er Gjallar bedre enn devourer og minst like god som rtw88 og 88x2bu? | Målingene er gjennomgått |
| **M6** | Vanlig Wi-Fi med WPA2 og WPA3 | Hastighet og CPU oppfyller kravene. **Tilkobling virker i engangs-VM**, hastighet er ikke målt. |
| **M7** | Herding, dokumentasjon og versjon 1 | Alle krav er oppfylt, og resultatene kan gjentas |

### Når stopper vi?

- **Stopp 1** kommer etter at noe av koden er skrevet, fordi adapteret mangler. Hvis nyeste rtw88 allerede oppfyller kravene til fangst, injeksjon og kanalbytte, er en ny driver vanskelig å forsvare teknisk.
- **Stopp 2:** Hvis Gjallar fortsatt er målbart dårligere enn beste kjernedriver etter optimalisering, avslutter vi driveren. Alternativet er å bruke funnene til å forbedre rtw88.

## 5. Før M0

- T3U Plus må være tilgjengelig, helst direkte i en Pi 5.
- Uferdige drivere lastes bare på en maskin eller VM uten viktige data.

## 6. Kjøre testene

| Kommando | Hva den gjør |
|---|---|
| `make test` | Enhetstester av tolkene og sendebeskrivelsen |
| `make fuzz` | Tilfeldige inndata til tolkene, sendebeskrivelsen og beregningene av effekt, forsterkning og hastighet i 40 sekunder hver |
| `make sparse` | Statisk kontroll av kjernemodulen |
| `make tables RTW88_TABLE=...` | Lager radiotabellene på nytt og sammenligner dem med kilden |
| `make vmtest` | Driveren mot simulert adapter i engangs-VM-er |
| `tests/radio/run.sh` | Monitor mode med ekte adapter på en vanlig maskin, mot rtw88. Laster driveren i kjernen. |

`make` krever kjernehoder for kjerne 6.18 eller nyere. `make vmtest` krever også QEMU for maskinens egen arkitektur, `busybox`, `cpio`, `iw`, `hostapd`, `wpasupplicant`, `wireless-regdb`, firmware for RTL8822B (`firmware-realtek` eller `linux-firmware`) og en kjerne med kprobes. Ingenting lastes i kjernen på maskinen. Testene er kjørt på arm64. Støtten for x86_64 er skrevet, men ikke prøvd.

Hele `make vmtest` tar rundt ti minutter på fire kjerner. Testkjernen fyller minne som er frigitt med et kjent mønster, slik at bruk av det blir oppdaget. `tests/vm/run.sh build <gruppe>` kjører bare én testgruppe, og `JOBS=2` begrenser hvor mange VM-er som kjører samtidig.

## 7. Bruke driveren

```
sudo modprobe mac80211
sudo insmod src/gjallar.ko
sudo iw phy phy0 interface add mon0 type monitor
sudo ip link set mon0 up
sudo iw dev mon0 set freq 5180 80MHz
```

- `sudo make install` installerer driveren fast og hindrer at `rtw88_8822bu` lastes automatisk. `sudo make uninstall` fjerner alt igjen.
- Vanlig Wi-Fi virker gjennom NetworkManager eller wpa_supplicant, uten egne innstillinger.
- Ta grensesnittet opp før du velger kanal. Omvendt rekkefølge gir en feilmelding, og på Kali også en ufarlig advarsel fra mac80211 i kjerneloggen. Med rtw88 godtar Kali begge rekkefølgene.
- Velg kanal før injeksjon, og på nytt hvis grensesnittet har vært tatt ned. Uten valgt kanal hører det bare det radioen er på, og kjernen kaster injiserte pakker uten å si fra. Det er prisen for at hvert monitor-grensesnitt har sin egen kanal. Med rtw88 går pakkene ut på kanalen radioen står på.
- Et monitor-grensesnitt og en tilkobling må bruke samme kanal. Den som kom først, beholder sin.
- Bytter ruteren kanal, kan ikke tilkoblingen følge etter så lenge et monitor-grensesnitt har valgt den gamle kanalen. Den kommer tilbake når monitor-grensesnittet lukkes.
- Navnet på `phy` kan være et annet. `iw phy` viser det.
- Driverne `rtw88_8822bu` og `88x2bu` må ikke være lastet samtidig, fordi de tar det samme adapteret.
- `usb3=0` holder adapteret i USB 2. USB 3 forstyrrer mottaket på 2,4 GHz, så det er best til opptak der.
- Tellerne ligger i `/sys/kernel/debug/ieee80211/phy0/gjallar/`.
- Kali-kjernen ber om at injiserte pakker sendes én gang uten å vente på ACK. Ber verktøyet om både en hastighet og flere forsøk i radiotap-hodet, venter Gjallar likevel på ACK.
