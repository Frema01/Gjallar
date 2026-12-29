# Gjallar: forundersøkelse

Linux-driver for Realtek RTL8812BU og RTL8822BU. Første testadapter er TP-Link Archer T3U Plus (`2357:0138`).

Dato: 24. desember 2026, med de første målingene på adapteret 28. desember. Resten av funnene bygger på kildekode, feilrapporter og andres målinger.

Slik er funnene merket:

- **[Kode]** lest direkte i kildekoden
- **[Målt av andre]** publiserte målinger som vi ikke har gjentatt
- **[Rapportert]** brukerrapport som ikke er bekreftet av oss
- **[Målt]** målt av oss på en ekte T3U Plus
- **[Simulert]** gjenskapt av oss med et simulert adapter, ikke på en ekte radio
- **[Antatt]** vår vurdering, må testes

## 1. Konklusjon

**Anbefaling: gå videre, men med to stoppunkter.** Prosjektet er teknisk mulig, og det finnes et reelt hull å fylle. Hullet er smalere enn vi trodde.

1. **Ingen av de undersøkte driverne kombinerer presis injeksjon, raske kanalbytter og vanlige Linux-verktøy.** rtw88 og 88x2bu fungerer med vanlige verktøy, men ignorerer hastigheten som injeksjonsverktøyet ber om. devourer har presis injeksjon og raske kanalbytter, men er et bibliotek utenfor kjernen uten et vanlig monitor-grensesnitt.
2. **Målet bør være «like presis som devourer, gjennom vanlige Linux-verktøy».** «Raskere nedlasting enn rtw88» er et dårlig mål, fordi radioen og firmwaren er de samme.
3. **En ny driver er ikke den raskeste løsningen.** Flere av feilene kan rettes i rtw88 med små endringer. Gjallar er riktig valg hvis læring, kontroll og et selvstendig prosjekt er en del av målet.

## 2. Dagens drivere

| | rtw88 | 88x2bu | devourer |
|---|---|---|---|
| Type | Kjernedriver på mac80211 | Kjernedriver med egen Wi-Fi-logikk | Bibliotek utenfor kjernen (libusb) |
| Direkte bruk med airodump-ng og aireplay-ng | Ja | Ja | Fant ikke støtte. Har et virtuelt nettverkskort for vanlig trafikk, men ikke et monitor-grensesnitt. |
| Hastighet valgt per injisert pakke | Ignoreres **[Kode]** | Ignoreres **[Kode]** | Ja, ifølge dokumentasjonen |
| Sekvensnummer i injiserte styringspakker | Settes av maskinvaren **[Kode]** | Beholdes **[Kode]** | Ikke undersøkt |
| Kodestørrelse | Ca. 20 000 linjer for denne brikken, pluss 22 204 linjer tabeller | Ca. 782 000 linjer `.c` og `.h`, inkludert tabeller og andre brikker | Ca. 120 000 linjer for mange brikker |
| Lisens | GPL-2.0 eller BSD-3-Clause | GPL-2.0 | GPL-2.0 |
| Status | Aktivt vedlikeholdt | Vedlikeholdes av frivillige, utvikleren anbefaler rtw88 | Svært aktiv |

### Historikk

- **rtw88** kom inn i Linux i april 2019. USB-støtte og `rtw8822bu` kom i desember 2022. USB 3 og samlet mottak kom i 2024. USB-filen har hatt 63 endringer, og de siste er fra desember 2026. Vi konkurrerer altså mot en driver som stadig blir bedre.
- **88x2bu** bygger på Realteks egen kode fra 2021. README oppgir støtte for kjerne 5.12 til 6.14 og for 6.18.4 og nyere på Debian-baserte systemer.
- **devourer** startet i 2024 og brukes til videolenker for droner. Det støtter RTL8822BU, og prosjektet kepyur, som bygger på devourer, oppgir T3U Plus (`2357:0138`) som testet.

### Kanalbytte

Dette er den tydeligste målbare forskjellen. Tallene viser hvor lenge radioen er taus ved bytte mellom kanal 36 og 40. **[Målt av andre]**

| Driver | Median | p99 | Tid før kommandoen er ferdig (median) |
|---|---|---|---|
| rtw88, kjerne 6.18 | 52,0 ms | 60,6 ms | 84,0 ms |
| 88x2bu-variant | 1,08 ms | 4,42 ms | 66,3 ms |
| devourer, vanlig metode | 2,75 ms | 5,44 ms | 1,82 ms |
| devourer, via firmware | 1,44 ms | 5,05 ms | ikke oppgitt |

Forbehold:

- devourer-prosjektet har målt både seg selv og konkurrentene.
- Vilkårene var ikke like. rtw88 kjørte over USB 2, og 88x2bu-varianten kjørte i en virtuell maskin med kjerne 5.15.
- Målingene ble gjort på Archer T3U, ikke T3U Plus.

Tallene viser likevel at brikken selv kan bytte kanal på noen få millisekunder.

## 3. Rapporterte problemer: hva gjelder fortsatt?

Kontrollert mot Linux-hovedgrenen (7.4 under utvikling) 24. desember 2026.

| Problem | Status | Grunnlag |
|---|---|---|
| Injiserte pakker får ikke ønsket hastighet | **Finnes fortsatt** | **[Kode]** Koden i `tx.c` leser aldri hastigheten. [Forslag 468](https://github.com/lwfinger/rtw88/pull/468) er åpent og testet på RTL8821CU. **[Simulert]** Alt gikk ut med 6 Mbit/s, også når verktøyet ba om 1 eller 54 Mbit/s. **[Målt]** På 2,4 GHz bekreftet ruteren alt med 1 Mbit/s, uansett hvilken hastighet vi ba om. |
| Kanalen låser seg når et vanlig grensesnitt også er oppe | **Finnes fortsatt** | **[Rapportert]** på RTL8814AU i [sak 453](https://github.com/lwfinger/rtw88/issues/453). **[Kode]** og **[Simulert]** også for RTL8822BU, se under. |
| Feil kanal på pakker rett etter kanalbytte | **Finnes fortsatt** | **[Kode]** Pakken merkes med kanalen som gjelder når den behandles, ikke når den ble mottatt. **[Simulert]** 395 av 1 811 pakker fikk feil kanal under rask hopping. **[Målt]** 40 av 705 beacons på et ekte adapter. |
| Mottaket på 2,4 GHz er borte etter noen kanalbytter | **Finnes fortsatt, funnet av oss** | **[Målt]** 18 av 56 bytter med rtw88, se under. |
| Mistede pakker vises ikke | **Finnes fortsatt** | **[Kode]** Når køen når 512 buffere, kastes data med bare en feilsøkingsmelding. |
| Opplasting stopper i USB 3 | **Ny og åpen** | **[Rapportert]** 22. desember i [sak 473](https://github.com/lwfinger/rtw88/issues/473). En rettelse er sendt inn, men er ikke i hovedgrenen. Årsaken står under. |
| Tidsavbrudd fra firmware på RTL8822BU | **Åpen, trolig flere årsaker** | **[Rapportert]** i [sak 430](https://github.com/lwfinger/rtw88/issues/430). Flere ser det bare i USB 3. **[Målt]** Mottaket i brikken låser seg i USB 3, også med rtw88, som da skriver den samme meldingen. Se `utviklingsplan.md`. **[Simulert]** Et stoppet USB-endepunkt gir noen av de samme feilmeldingene. |
| Høy CPU-bruk på Raspberry Pi 5 | **Åpen, én rapport** | **[Rapportert]** i [sak 446](https://github.com/lwfinger/rtw88/issues/446). Må gjenskapes. |
| Nedlasting stopper på 5 GHz | **Uavklart** | **[Rapportert]** i [sak 402](https://github.com/lwfinger/rtw88/issues/402). Én bruker ble kvitt feilen med firmware 30. Kali har allerede 30.20.0. |
| Aksesspunkt krasjer under last | **Rettet i hovedgrenen** | **[Kode]** Rettelsen kom i oktober 2026. En bruker bekreftet at den virker i [sak 438](https://github.com/lwfinger/rtw88/issues/438). |

### Hvorfor mottaket på 2,4 GHz blir borte

Etter omtrent hvert tredje bytte til en kanal på 2,4 GHz hører radioen ingenting. Det varer som regel til neste kanalbytte. På 5 GHz skjedde det ikke. **[Målt]**

Et kanalbytte slutter med at mottaket slås av og på, og at forsterkningen endres et øyeblikk. Ifølge Realteks egen driver er det endringen i forsterkningen som setter radioen i mottaksmodus, og den gjøres sist. rtw88 gjør den først. **[Kode]**

| Besøk på 0,5 sekunder på 2,4 GHz | Hørte ingenting |
|---|---|
| rtw88 | 18 av 56 |
| Gjallar med samme rekkefølge som rtw88 | 22 av 56 |
| Gjallar med forsterkningen sist | 0 av 56 |

Senere kjøringer av samme prøve ga 16 av 56 med rtw88 og 0 av 56 med Gjallar. Den ligger i testsettet som `realdeafrtw` og `realdeafgj`.

Dette kan også forklare noe av det som oppleves som at adapteret låser seg.

### Hvorfor kanalen låser seg

Feilen ligger i samspillet mellom driveren og mac80211, ikke i adapteret.

- rtw88 lar mac80211 ha ett felles, skjult monitor-grensesnitt. Det forsvinner når et vanlig grensesnitt som `wlan0` åpnes, og da mister monitor-grensesnittet kanalen sin. **[Kode]**
- På vanlige kjerner svarer kommandoen for kanalbytte deretter «opptatt». **[Kode]**
- Kali har en endring i kjernen som fjerner denne kontrollen. Der svarer kommandoen at alt gikk bra, men radioen flytter seg ikke. **[Kode]** og **[Simulert]**
- NetworkManager åpner gjerne `wlan0` av seg selv. Derfor kan låsingen komme uten at brukeren har gjort noe.

Dette passer med låsingen som er grunnen til prosjektet, men er ikke bekreftet på et ekte adapter. En annen årsak er bekreftet der: I USB 3 kan mottaket i brikken låse seg, og med rtw88 kommer det ikke tilbake. **[Målt]** Se `utviklingsplan.md`.

### Hvorfor opplasting stopper i USB 3

Når sendebufferne i brikken er fulle, kan en overføring feile i USB 3. Da stopper USB-endepunktet, og alt som sendes gjennom det, går tapt til adapteret tas ut. Realteks egen driver setter en bit i register `0xFE5B` som får brikken til å vente i stedet. rtw88 gjør ikke det. **[Kode]**

Vi etterlignet feilen ved å stoppe ett endepunkt om gangen. rtw88 startet ingen av dem igjen: trafikken gjennom endepunktet ble borte, og en ny innlogging mislyktes. **[Simulert]**

## 4. Forbedringspotensial

| Område | Potensial | Vurdering |
|---|---|---|
| Injeksjon | **Stort** | Hastighet, sekvensnummer og bekreftet sending kan styres per pakke. |
| Kanalbytte | **Stort** | Fra omtrent 52 ms til under 5 ms ser realistisk ut. |
| Pålitelig fangst | **Middels til stort** | Riktig kanalmerking og synlig teller for tapte pakker. |
| Stabilitet | **Middels** | Kontrollert gjenoppretting når USB eller firmware stopper. |
| CPU-bruk | **Usikkert** | rtw88 kopierer hver mottatte pakke. Det var et bevisst valg i 2024, så vi må måle før vi endrer noe. |
| Sikkerhet | **Middels** | rtw88 fikk flere rettelser i 2026 for data fra adapteret som ikke ble godt nok kontrollert. Vi kan bygge inn og teste kontrollene fra start. |
| Minne | **Lite** | rtw88-modulene bruker rundt 400 kB, pluss 256 kB mottaksbuffere. Vi kan trolig spare rundt 150 kB på tabellene, men det merkes ikke på en Pi med 8 GB. |
| Nedlastingshastighet | **Lite** | Begrenses av radio og firmware. Målet er å være like god. |

## 5. Hva kan lages fra bunnen av?

| Del | Løsning |
|---|---|
| USB, mottak, sending, monitor mode, injeksjon, kanalstyring, feilhåndtering | Skrives selv |
| Registeradresser, oppstartsrekkefølge og meldingsformat til firmware | Fakta fra åpne drivere, men egen kode og kildehenvisning |
| Radiotabeller | Hentes fra rtw88 med opphavsrett og lisens bevart |
| Firmware | Realteks fil, uendret og lastet fra systemet |

- **Omfang:** De betingede radiotabellene har 21 309 rader. En simulering av tabelleseren viser at ett adapter bruker omtrent 2 900.
- **Kontroll:** USB-trafikken fra rtw88 kan logges og brukes til å bekrefte at vår oppstart er riktig.
- **Begrensning:** Prosjektet kan ikke kalles «clean room», fordi eksisterende kildekode er lest.

## 6. Språk: C

| | C | Rust | Blanding |
|---|---|---|---|
| Tilgang til mac80211 | Full | Fant ingen ferdig kobling | Krever egen kobling |
| USB-dataoverføring | Full | Mangler i kjernens USB-modul | Krever egen kobling |
| Minnesikkerhet | Krever disiplin og testing | Sterkest | Sterk bare i Rust-delen |
| Ytelse | Høy | Omtrent lik **[Antatt]** | Omtrent lik **[Antatt]** |
| Vedlikehold | Enklest | Koblingene må vedlikeholdes selv | Mest komplisert |

Kjernens USB-modul for Rust (`rust/kernel/usb.rs`) håndterer registrering og enhets-ID, men ikke kontrollmeldinger eller dataoverføring. Med Rust måtte vi først ha bygget store, usikre koblinger. Det ville fjernet mye av sikkerhetsgevinsten og forsinket monitor mode.

Vi kompenserer for svakhetene i C med streng kontroll av alle data fra adapteret, fuzzing, KASAN og statisk analyse.

## 7. Lisenser

| Del | Lisens | Konsekvens |
|---|---|---|
| Gjallar | GPL-2.0-only | Passer med kjernen |
| Tabeller fra rtw88 | GPL-2.0 eller BSD-3-Clause | Kan brukes. Realteks opphavsrettslinje må stå. |
| Firmware `rtw8822b_fw.bin` | Realteks egen | Kan deles uendret med lisensteksten. Reversering er forbudt. |

- Firmwaren legges ikke i prosjektet. Den følger med pakken `firmware-realtek` eller `linux-firmware`.
- Realteks navn kan bare brukes til å beskrive hvilken brikke som støttes. Prosjektet må ikke fremstå som godkjent av Realtek.

Dette er en teknisk gjennomgang av lisenstekstene, ikke juridisk rådgivning.

## 8. Risikoer

| Risiko | Sannsynlighet | Tiltak |
|---|---|---|
| rtw88 får god injeksjon før Gjallar er ferdig | Høy | Mål mot nyeste rtw88 ved hvert stoppunkt |
| Udokumentert oppførsel i brikken | Høy | Sammenlign USB-logger med rtw88, og ta små steg |
| Dårligere radioytelse | Middels | Bruk kjente tabeller, og test tidlig |
| Låsingen har flere årsaker enn den vi fant | Middels | Test samme adapter med tre drivere og på flere maskiner |
| Krasj i kjernen | Høy under utvikling | Bruk en engangs-VM, ikke en maskin med viktige data |
| Virtuelle maskiner påvirker målingene | Høy | Endelige tall hentes bare fra Pi 5 |
| Prosjektet blir for stort | Høy | Monitor mode først. Aksesspunkt og flere brikker venter. |

## 9. Dette vet vi ikke ennå

- Om feilene i avsnitt 3 er hele forklaringen på at adapteret låste seg.
- Hvorfor nedlasting stopper på 5 GHz for noen. En nedlasting på 24 MB i simulatoren stoppet verken med rtw88 eller Gjallar.
- Hvorfor CPU-bruken er høy på Raspberry Pi 5. Det må måles på en Pi 5.
- Om T3U Plus gir samme kanalbyttetider som T3U.
- Om andre T3U Plus har samme radiovariant. Vår har type 3 og brikkeversjon D.
- Om firmwarens raske kanalbytte er stabilt i en mac80211-driver.
- Hva som får mottaket i brikken til å låse seg i USB 3. Driveren løser det opp, men kan ikke hindre det.
- Om USB 3 virker stabilt i mange timer. Monitor mode, injeksjon og vanlig Wi-Fi virker i korte prøver. I en virtuell maskin forsvinner adapteret når det bytter fra USB 2 til USB 3, og må kobles til igjen.

## 10. Kilder

- [Linux rtw88, hovedgrenen](https://github.com/torvalds/linux/tree/master/drivers/net/wireless/realtek/rtw88), lest 24. desember 2026
- [lwfinger/rtw88](https://github.com/lwfinger/rtw88), versjon `f1dd7c3`
- [morrownr/88x2bu-20210702](https://github.com/morrownr/88x2bu-20210702), versjon `418d71c`
- [OpenIPC/devourer](https://github.com/OpenIPC/devourer), versjon `88b5daf`
- [Kanalbytte i kjernedrivere, måling](https://github.com/OpenIPC/devourer/blob/master/docs/experiments/kernel-channel-switch-baseline.md)
- [Kanalbytte via firmware, måling](https://github.com/OpenIPC/devourer/blob/master/docs/experiments/kernel-channel-switch-offload.md)
- [gilankpam/kepyur](https://github.com/gilankpam/kepyur), liste over testede adaptere
- [Firmwarelisens i linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/main/LICENCE.rtlwifi-firmware.txt)
- [Rust-støtte for USB i kjernen](https://github.com/torvalds/linux/blob/master/rust/kernel/usb.rs)
