# Stacja pogodowa – odbiornik ESP-NOW

Odbiornik danych pogodowych na płytce **CYD 4.0" (ESP32-3248S040)** – ESP32
ze zintegrowanym wyświetlaczem **4.0" SPI TFT (ST7796, 480×320) z kontrolerem
dotyku XPT2046**. Opis i test samej płytki: projekt [`../CYD`](../CYD/README.md).
Urządzenie odbiera przez ESP-NOW pakiety JSON wysyłane przez nadajnik
(płytka XIAO ESP32S3, projekt `../sender`) i pokazuje je na ekranie.

## Funkcje

- Odbiór pakietów ESP-NOW wyłącznie od zdefiniowanego nadajnika (filtr po MAC).
- Ekran główny z czterema kafelkami: temperatura, wilgotność, ciśnienie,
  poziom i napięcie baterii nadajnika.
- Interfejs w stylu "dot matrix": ciemne karty na ciepłym gradiencie, cyfry
  i wykresy z kropek, biel i jeden pomarańczowy akcent (bieżący punkt,
  ostrzeżenia, aktywny przycisk). Na kafelkach miniwykresy: przebieg
  temperatury i ciśnienia z 24 h, pierścień wilgotności, matryca baterii
  (pomarańczowa od 20 % w dół). Nieaktualne odczyty są przygaszone.
- Pasek stanu: *Czekam na dane* / *Online* / *Brak danych* (brak pakietu
  przez 35 min – nadajnik wysyła co 15 min, więc zgubienie jednego pakietu
  jest tolerowane).
- Stopka: czas od ostatniego odczytu, licznik pakietów, RSSI.
- Po restarcie ekran od razu pokazuje ostatni odczyt z historii (z wiekiem
  liczonym ze znacznika czasu, a bez niego – *przed restartem*).
- Dolny pasek z 6 przyciskami przełączającymi ekrany: *ODCZYTY*, *TEMP*,
  *WILG*, *CIŚN*, *INFO*, *ZEGAR*.
- Zegar stołowy (*ZEGAR*): godzina i minuty na cały ekran, bez nagłówka
  i paska przycisków – patrz [Zegar stołowy](#zegar-stołowy).
- Wykresy dobowe (ostatnie 24 h z historii) temperatury, wilgotności
  i ciśnienia: oś czasu kończy się na najbliższej pełnej godzinie, siatka
  co 1 h (opis co 2 h, o północy data); oś wartości z siatką co 1 °C / 1 % /
  1 hPa i opisami co 1/2/5/10… jednostek (tak, żeby się nie nakładały),
  zakres w pełnych jednostkach dopasowany do odczytów (min. 2 jednostki).
  Nad wykresem min, max i bieżąca wartość. Linia to płynna krzywa z kropek
  (wartości ujemne temperatury na pomarańczowo)
  (monotoniczna interpolacja sześcienna); wilgotność i ciśnienie są
  dodatkowo wygładzane (regresja lokalna z wagami Gaussa, σ = 30 min / 1 h),
  bo zapisywane są w pełnych jednostkach. Przerwa w linii = odstęp między
  odczytami ponad 35 min. Wykres wymaga zsynchronizowanego zegara (NTP).
- Ekran informacji i stanu baterii: poziom i napięcie baterii nadajnika
  (ze zmianą napięcia w ciągu ostatnich 24 h, gdy historia obejmuje min.
  1 h), czas od ostatniego odczytu, MAC odbiornika i nadajnika, kanał
  ESP-NOW, napięcie czujnika światła z bieżącą korektą jasności, liczba
  pakietów, RSSI, czas pracy, wolna pamięć.
- Suwak jasności na ekranie informacji ustawia poziom bazowy podświetlenia
  (zapisywany w NVS).
- Automatyczna jasność z fotorezystora (przycisk *Auto* obok suwaka, stan
  zapisywany w NVS): jasność = poziom bazowy z suwaka + korekta z czujnika
  (ciemniej w ciemnym pomieszczeniu, jaśniej w jasnym). Suwak działa też
  w trybie auto – przesuwa całą charakterystykę. Płynne przejścia, filtr
  i histereza przeciw migotaniu. Napięcie z czujnika i korektę widać na
  ekranie informacji – patrz [Fotorezystor](#fotorezystor).
- Historia odczytów z ostatniego miesiąca (2976 odczytów co 15 min) w pamięci
  flash ESP (LittleFS), ze znacznikiem czasu z NTP – patrz
  [Historia odczytów](#historia-odczytów).
- Kalibracja dotyku przy pierwszym uruchomieniu (zapisywana w NVS);
  ponownie: przycisk *KALIBRACJA* na ekranie informacji (przytrzymaj 1 s)
  albo, gdy dotyk jest zbyt rozregulowany, przy starcie –
  ponowną kalibrację wymusza przytrzymanie ekranu przez pierwsze 3 s (pasek postępu)
  (napis *Przytrzymaj ekran, aby skalibrować dotyk*).
- Ekran startowy z listą kroków i ich wynikami: połączenie Wi-Fi, pobranie
  czasu NTP (z licznikiem sekund), wczytanie historii, uruchomienie ESP-NOW.
  Dotyk w tym czasie nie działa.

## Sprzęt

| Element      | Opis                                                        |
|--------------|-------------------------------------------------------------|
| Płytka       | CYD 4.0" – ESP32-3248S040 (wersja z dotykiem rezystancyjnym) |
| MCU          | ESP32-D0WD-V3, 240 MHz, 4 MB flash, **bez PSRAM**            |
| Wyświetlacz  | 4.0" TFT IPS, sterownik ST7796, 480×320                     |
| Dotyk        | Rezystancyjny, kontroler XPT2046                            |
| Zasilanie    | USB (mostek USB-UART, `/dev/ttyUSB0`)                       |

Wszystko jest połączone na płytce – nie trzeba nic lutować. Piny są
zgodne z [`../CYD/include/cyd_config.h`](../CYD/include/cyd_config.h)
i ustawione w `src/lgfx_config.h`.

## Piny płytki

Wyświetlacz i kontroler dotyku dzielą magistralę **HSPI (SPI2_HOST)**,
każdy ma własny CS.

| Sygnał           | GPIO | Uwagi                                                   |
|------------------|------|---------------------------------------------------------|
| SCLK             | 14   | ekran + dotyk                                           |
| MOSI             | 13   | ekran + dotyk                                           |
| MISO             | 12   | ekran + dotyk; pin strapping – nic z pull-upem          |
| CS ekranu        | 15   |                                                         |
| DC ekranu        | 2    |                                                         |
| RESET ekranu     | –    | sprzężony z EN (reset ESP32)                            |
| Podświetlenie    | 27   | PWM (kanał 7, 12 kHz)                                   |
| CS dotyku        | 33   | 2,5 MHz                                                 |
| IRQ dotyku       | 36   | nieużywany (`PIN_TOUCH_IRQ = -1`), dotyk odpytywany     |
| Fotorezystor     | 35   | ADC1_CH7, tylko wejście (zewnętrzny dzielnik)           |
| Dioda RGB        | 4/16/17 | R/G/B, aktywna stanem niskim – gaszona przy starcie  |

### Fotorezystor

Fotorezystor jest podłączony do **GPIO 35** (ADC1_CH7 – ADC2 nie działa
przy włączonym Wi-Fi) jako dzielnik napięcia: fotorezystor do 3,3 V,
rezystor 10 kΩ do GND, środek dzielnika do GPIO 35. GPIO 35 jest tylko
wejściem i nie ma wewnętrznych rezystorów podciągających, więc rezystor
dzielnika jest konieczny. Progi `LIGHT_DARK_MV`/`LIGHT_BRIGHT_MV`
(300–2600 mV) dobrano dla GL5528 + 10 kΩ.

W trybie *Auto* do poziomu bazowego z suwaka dodawana jest korekta: przy
napięciu w połowie zakresu `LIGHT_DARK_MV`..`LIGHT_BRIGHT_MV` zerowa,
poniżej połowy jasność schodzi liniowo do 5 % (`AUTO_MIN`) przy
`LIGHT_DARK_MV` i niżej – niezależnie od poziomu suwaka – a przy
`LIGHT_BRIGHT_MV` i powyżej wynosi ok. +48 % (`AUTO_SWING`). Kod zakłada, że więcej światła daje wyższe
napięcie; przy odwrotnym dzielniku (fotorezystor do GND) ustaw
`LIGHT_INVERTED = true`. Stałe są w `src/display.cpp`; bieżące napięcie i korektę
pokazuje wiersz *Czujnik światła* na ekranie informacji.

### Pamięć RAM (brak PSRAM)

Cały ekran w 16 bitach to 300 KB, a ESP32 ma ok. 320 KB SRAM. Dlatego
wszystkie elementy ekranu korzystają z jednego bufora 58,5 KB
(`BAND_PIXELS` w `src/display.cpp`): mniejsze (nagłówek, kafelek, pasek
przycisków) mieszczą się w nim w całości, a wykres, zegar i ekran informacji są
rysowane pasami (`drawBanded()`), bez migotania.

### Uwagi

- Zegar zapisu SPI to 40 MHz. Przy artefaktach na obrazie obniż
  `freq_write` do 27 MHz w `src/lgfx_config.h`.
- Kolory odwrócone → `cfg.invert = true`; zamienione R z B →
  `cfg.rgb_order = true`; obraz obrócony o 180° → `lcd.setRotation(3)`
  w `src/display.cpp`.

## Zegar stołowy

Przycisk *ZEGAR* na dolnym pasku włącza zegar na cały ekran; dotknięcie
w dowolnym miejscu wraca do poprzedniego ekranu. Po restarcie odbiornik
startuje z ekranem *ODCZYTY*.

- Godzina w formacie `GG:MM` (24 h, czas lokalny według `TIME_ZONE`) –
  cyfry 7×15 z kropek w kroju komputerowym (tablica `CLOCK_FONT`).
- Pomarańczowy dwukropek płynnie pulsuje. Czas jednego pulsu to
  `COLON_PERIOD_MS` (domyślnie 2000 ms). Odświeżany jest przy tym tylko
  obszar dwukropka (25 klatek/s), a cały ekran – po zmianie minuty,
  po nowym odczycie i gdy odczyt staje się nieaktualny.
- Pod godziną symbol termometru i temperatura z nadajnika; przygaszone, gdy
  odczyt jest nieaktualny, `---` przy braku odczytu.
- Bez czasu z NTP zamiast godziny widać `--:--`.

Tablica i stałe są w `src/display.cpp`.

## Historia odczytów

Każdy odebrany pakiet zapisywany jest w pamięci flash ESP – w pliku
`/history.bin` na systemie plików LittleFS (partycja `spiffs` ok. 900 KB,
tabela partycji `huge_app.csv`).
Plik jest buforem cyklicznym na **2976 odczytów (31 dni × 96)** – gdy jest
pełny, nowy odczyt nadpisuje najstarszy. Jeden odczyt zajmuje 16 B, cały
plik ok. 47 KB. Historia przetrwa restart, odłączenie zasilania i wgranie
nowego programu (`upload` nie nadpisuje partycji `spiffs`; robi to tylko
`uploadfs`).

Odczyt historii przez port szeregowy (115200 baud, `pio device monitor`):

- wpisz `h` w monitorze portu – wypisana zostanie cała historia (CSV).
  Przy starcie historia nie jest wypisywana automatycznie: port UART nie
  wie, czy terminal jest otwarty, a ok. 3000 wierszy blokowałoby start.

```
time,boot,uptime_s,temperature_c,humidity_pct,pressure_hpa,battery_pct,battery_v,rssi_dbm
2026-11-07 14:30:12,3,,23.5,45,1013,87,4.08,-61
,4,35,23.4,45,1013,87,4.08,-62
```

- `time` – czas lokalny odbioru (strefa CET/CEST).
- `boot` – numer uruchomienia odbiornika.
- `uptime_s` – sekundy od startu; wypełniane zamiast `time`, gdy zegar nie
  był zsynchronizowany (patrz [Czas z Wi-Fi](#czas-z-wi-fi-ntp)).
- Puste pole oznacza brak odczytu danego czujnika.
- Okres przechowywania: `HISTORY_DAYS` w `src/history.h`. Po zmianie plik
  jest przebudowywany przy starcie z zachowaniem najnowszych odczytów.
- Uszkodzony plik (lub zmiana formatu wpisu) jest tworzony od nowa.
- Przy pierwszym starcie z LittleFS historia z dawnej wersji (zapisywana
  w NVS) jest jednorazowo przenoszona do pliku, a NVS czyszczone.
- Po restarcie ekran od razu pokazuje ostatni zapisany odczyt.

## Czas z Wi-Fi (NTP)

Odbiornik nie ma zegara czasu rzeczywistego, więc czas pobiera z serwera NTP
(`tempus1.gum.gov.pl`, zapasowo `pool.ntp.org` i `time.google.com`) przez
Wi-Fi. Dane sieci wpisz w `src/wifi_secrets.h` (plik jest w `.gitignore`;
skopiuj wzór `src/wifi_secrets.example.h`). **Bez tego pliku projekt się nie
skompiluje.**

```c
#define WIFI_SSID "MojaSiec"
#define WIFI_PASSWORD "haslo"
```

ESP-NOW działa na stałym kanale `ESPNOW_CHANNEL`, a połączenie z routerem
przestawia radio na kanał routera. Dlatego odbiornik łączy się z Wi-Fi
tylko na czas synchronizacji (kilka sekund), potem rozłącza się i wraca na
kanał ESP-NOW; między synchronizacjami czas odmierza zegar ESP.

- Synchronizacja przy starcie, przed uruchomieniem ESP-NOW (maks. ok. 55 s:
  do 30 s na połączenie z Wi-Fi (z ponawianiem) i do 25 s na odpowiedź NTP, zapytanie
  ponawiane co 7 s), potem co 6 h; po nieudanej próbie ponowienie przy następnym pakiecie (co 15 min).
- Kolejne synchronizacje startują 3 s po odebraniu pakietu (`SYNC_DELAY_MS`) –
  do następnego zostaje 15 min, więc żaden odczyt nie przepada.
- Zegar nadajnika: w odpowiedzi na każdy pakiet odbiornik od razu (jeszcze
  w callbacku odbioru, na kanale ESP-NOW) odsyła nadajnikowi bieżący czas
  `{"Time":<s>,"Us":<µs>}`. Nadajnik ustawia według niego zegar i wysyła
  odczyty o pełnych kwadransach (`:00`, `:15`, `:30`, `:45`). Bez czasu z NTP
  odbiornik nie odpowiada, a nadajnik wysyła co 15 min od startu.
- Pusty `WIFI_SSID` wyłącza synchronizację (odczyty zapisywane bez czasu).
- Router musi obsługiwać 2,4 GHz.

## Struktura projektu

```
ESP-NOW/
├── common/
│   └── packet.h        # format ramek, kanał, MAC nadajnika, klucze JSON, strefa czasowa
├── sender/             # projekt nadajnika
└── receiver/           # ten projekt
    ├── platformio.ini
    └── src/
        ├── main.cpp        # Wi-Fi/ESP-NOW, odbiór i parsowanie JSON, odsyłanie czasu
        ├── display.h/.cpp  # interfejs użytkownika, zegar, dotyk, jasność
        ├── ui.h/.cpp       # styl: kolory, tło, karty, kropki, tekst
        ├── ui_fonts.h      # fonty: matrycowy 5x7 i mono 13 px
        ├── history.h/.cpp  # historia odczytów (miesiąc) na LittleFS
        ├── timesync.h/.cpp # Wi-Fi + NTP, znacznik czasu
        ├── wifi_secrets.h  # SSID i hasło Wi-Fi (poza gitem)
        └── lgfx_config.h   # piny i konfiguracja LovyanGFX
```

## Format danych

Ładunek ramki ESP-NOW to tekst JSON (maks. 250 B), np.:

```json
{"Temperature":23.5,"Humidity":45,"Pressure":1013,"Battery":87,"BatteryVoltage":4.08}
```

Pole ma wartość `null`, gdy odczyt danego czujnika się nie powiódł – na ekranie
wyświetlane jest wtedy `---`.

Na każdą ramkę odbiornik odpowiada nadajnikowi ramką z bieżącym czasem (czas
Unix UTC w sekundach i część mikrosekundowa), o ile ma czas z NTP:

```json
{"Time":1762700400,"Us":123456}
```

## Konfiguracja

W pliku `../common/packet.h`:

- `SENDER_MAC` – adres MAC nadajnika (ramki od innych urządzeń są pomijane),
- `ESPNOW_CHANNEL` – kanał Wi-Fi (musi być taki sam w nadajniku i odbiorniku),
- `TIME_ZONE` – strefa czasowa (POSIX TZ) używana przez obie płytki.

MAC odbiornika jest wypisywany na porcie szeregowym przy starcie oraz
widoczny na ekranie informacji.

## Budowanie i wgrywanie

Wymagany [PlatformIO](https://platformio.org/). Biblioteki (pobierane
automatycznie): `ArduinoJson ^7.2.0`, `LovyanGFX ^1.2.7`.

```bash
cp src/wifi_secrets.example.h src/wifi_secrets.h   # raz, potem wpisz SSID i hasło
pio run                  # kompilacja
pio run -t upload        # wgranie (port /dev/ttyUSB0 ustawiony w platformio.ini)
pio device monitor       # monitor portu szeregowego (115200 bd)
```

Linux: jeśli wgrywanie zgłasza brak dostępu do `/dev/ttyUSB0`, dodaj
użytkownika do grupy `dialout` (`sudo usermod -aG dialout $USER`).

## Obsługa

| Akcja                                        | Efekt                                 |
|----------------------------------------------|---------------------------------------|
| Przytrzymanie ekranu przy pierwszym napisie (3 s)   | Ponowna kalibracja dotyku      |
| Przycisk na dolnym pasku                     | Przełączenie ekranu: *ODCZYTY*, *TEMP*, *WILG*, *CIŚN*, *INFO*, *ZEGAR* |
| Dotknięcie ekranu zegara                     | Powrót do poprzedniego ekranu         |
| Przeciąganie po suwaku (ekran *Info*)        | Zmiana bazowego poziomu jasności      |
| Przytrzymanie przycisku *KALIBRACJA* przez 1 s (ekran *Info*) | Ponowna kalibracja dotyku |
| Przycisk *Auto* (ekran *Info*)               | Włączenie/wyłączenie jasności automatycznej |
| `h` w monitorze portu szeregowego            | Wypisanie historii (CSV)              |
