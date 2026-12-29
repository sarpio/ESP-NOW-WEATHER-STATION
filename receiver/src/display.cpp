#include "display.h"
#include "history.h"
#include "lgfx_config.h"
#include "packet.h"
#include "timesync.h"
#include "ui.h"
#include <Arduino.h>
#include <Preferences.h>
#include <algorithm>
#include <math.h>
#include <time.h>

// Po tylu ms bez pakietu dane uznajemy za nieaktualne. Nadajnik wysyła co
// 15 min - limit 35 min toleruje zgubienie jednego pakietu.
static constexpr uint32_t DATA_TIMEOUT_MS = 35UL * 60000;

// Układ ekranu w poziomie 480x320
static constexpr int SCR_W = 480;
static constexpr int SCR_H = 320;
static constexpr int HEADER_H = 38;
static constexpr int NAV_H = 40; // pasek 6 przycisków na dole ekranu
static constexpr int NAV_Y = SCR_H - NAV_H;
static constexpr int MARGIN = 6; // odstęp kart od krawędzi i między sobą
static constexpr int CARD_R = 10;
static constexpr int FOOTER_H = 20;
static constexpr int FOOTER_Y = NAV_Y - FOOTER_H;
static constexpr int TILE_W = (SCR_W - 3 * MARGIN) / 2;
static constexpr int TILE_H = 107;
static constexpr int TILE_X[2] = {MARGIN, 2 * MARGIN + TILE_W};
static constexpr int TILE_Y[2] = {HEADER_H, HEADER_H + TILE_H + MARGIN};

// Suwak jasności na ekranie informacji
static constexpr int SLIDER_Y = 236; // górna krawędź paska suwaka
static constexpr int SLIDER_H = 40;

// Lista na ekranie informacji (obszar od HEADER_H do SLIDER_Y)
static constexpr int INFO_H = SLIDER_Y - HEADER_H;
static constexpr int INFO_ROW0 = 15; // środek pierwszego wiersza w obszarze
static constexpr int INFO_ROW_H = 18;
// Przycisk kalibracji dotyku w prawym dolnym rogu listy (współrzędne obszaru)
static constexpr int CAL_X = 336, CAL_Y = 118, CAL_W = 122, CAL_H = 28;
static constexpr uint32_t CAL_HOLD_MS = 1000; // przytrzymanie uruchamiające

// Wykres (obszar od HEADER_H do NAV_Y)
static constexpr int CHART_H = NAV_Y - HEADER_H;
static constexpr int PLOT_L = 52, PLOT_R = 460; // obszar danych na karcie
static constexpr int PLOT_T = 52, PLOT_B = CHART_H - 32;
static constexpr uint32_t CHART_SPAN_S = 24UL * 3600;
static constexpr int TRACK_X0 = 100;
static constexpr int TRACK_X1 = 310;
static constexpr int KNOB_R = 9;
// Przycisk "Auto" (jasność z fotorezystora) na prawo od suwaka
static constexpr int AUTO_X = 390, AUTO_W = 72, AUTO_H = 26;

// Jasność podświetlenia (PWM 0..255)
static constexpr uint8_t BRIGHT_MIN =
    0; // suwak od zera (0 = podświetlenie wyłączone)
static constexpr uint8_t BOOT_MIN =
    26; // 10%: po restarcie ekran nigdy nie jest wygaszony
static constexpr uint8_t AUTO_MIN =
    5; // 5%: jasność w pełnej ciemności (tryb auto)
// Poziom bazowy ustawiany suwakiem (zapisywany w NVS); ta wartość jest
// używana tylko przy pierwszym uruchomieniu, zanim cokolwiek zapisano.
static constexpr uint8_t BASE_FIRST_BOOT = 200;

// Automatyczna jasność: jasność = poziom bazowy z suwaka + korekta
// z fotorezystora. Przy średnim oświetleniu (połowa zakresu
// LIGHT_DARK_MV..LIGHT_BRIGHT_MV) korekta jest zerowa. Poniżej połowy
// jasność schodzi liniowo od poziomu bazowego do AUTO_MIN (5%) przy
// LIGHT_DARK_MV i niżej - niezależnie od ustawienia suwaka. Powyżej
// połowy rośnie do +AUTO_SWING/2 przy LIGHT_BRIGHT_MV. Progi dla fotorezystora
// GL55xx z rezystorem 10 kΩ; bieżące napięcie widać na ekranie informacji.
static constexpr int LIGHT_DARK_MV = 300;
static constexpr int LIGHT_BRIGHT_MV = 2600;
static constexpr int AUTO_SWING = 255 - BRIGHT_MIN;
// Polaryzacja dzielnika: false - fotorezystor do 3,3 V, rezystor do GND
// (więcej światła = wyższe napięcie); true - odwrotnie (fotorezystor do GND)
static constexpr bool LIGHT_INVERTED = false;
static constexpr int LIGHT_HYST_MV = 40; // martwa strefa przeciw migotaniu
static constexpr uint32_t LIGHT_READ_MS = 100;
static constexpr uint32_t BRIGHT_STEP_MS = 30; // płynne przejście jasności

static LGFX lcd;

// Rysowanie bez migotania przez bufor w RAM. Płytka nie ma PSRAM, a cały
// ekran w 16 bitach to 300 KB - dlatego wszystkie elementy korzystają
// z jednego wspólnego bufora, a większe obszary (wykres, ekran informacji)
// są rysowane pasami: funkcja rysująca jest wywoływana raz na każdy pas
// (Canvas przycina rysowanie do pasa), a gotowy pas trafia na ekran.
static constexpr int BAND_PIXELS = SCR_W * 61; // 58,5 KB: wykres w 4 pasach,
                                               // kafelek w jednym
static uint16_t *bandBuf = nullptr;

// Rysuje obszar w x h w punkcie (x0, y0) ekranu. draw(c) rysuje w c we
// współrzędnych obszaru (0,0 = lewy górny róg); tło jest już narysowane.
template <class F>
static void drawBanded(int x0, int y0, int w, int h, F &&draw) {
  if (!bandBuf)
    return;
  const int rows = std::min(h, BAND_PIXELS / w);
  for (int by = 0; by < h; by += rows) {
    const int bh = std::min(rows, h - by);
    Canvas c{bandBuf, w, by, by + bh, x0, y0};
    uiBackground(c);
    draw(c);
    lcd.pushImage(x0, y0 + by, w, bh, (const lgfx::swap565_t *)bandBuf);
  }
}

static void drawBackground() {
  drawBanded(0, 0, SCR_W, SCR_H, [](Canvas &) {});
}

// Kolejność = kolejność przycisków na dolnym pasku
enum class Screen : uint8_t { Main, Temp, Hum, Press, Info, Clock, Count };
static constexpr int SCREEN_COUNT = (int)Screen::Count;
static const char *const NAV_LABELS[SCREEN_COUNT] = {"ODCZYTY", "TEMP", "WILG",
                                                     "CIŚN", "INFO", "ZEGAR"};
static Screen screen = Screen::Main;
static Screen clockReturn = Screen::Main; // ekran, do którego wraca zegar
static bool fullRedraw = true;
static uint8_t ownMac[6];
static uint8_t baseLevel = BASE_FIRST_BOOT;  // poziom bazowy (suwak)
static uint8_t savedBase = BASE_FIRST_BOOT;  // ostatnio zapisany w NVS
static uint8_t brightness = BASE_FIRST_BOOT; // aktualna jasność (PWM)
static bool autoBright = false;
static float lightMv = 0;   // napięcie z fotorezystora po filtracji
static int lightUsedMv = 0; // napięcie, z którego wyliczono korektę
static uint8_t autoTarget = BASE_FIRST_BOOT;

// ---------------------------------------------------------------------------
// Kalibracja dotyku (zapisywana w NVS)

// Czeka na puszczenie ekranu (300 ms bez dotyku)
static void waitTouchRelease() {
  lgfx::touch_point_t tp;
  for (uint32_t freeSince = millis(); millis() - freeSince < 300;) {
    if (lcd.getTouchRaw(&tp, 1))
      freeSince = millis();
    delay(20);
  }
}

static void runTouchCalibration(uint16_t cal[8]) {
  // Jednolite tło - calibrateTouch() czyści znaczniki jednym kolorem
  drawBanded(0, 0, SCR_W, SCR_H, [](Canvas &c) {
    uiFill(c, C_BLACK);
    const char *title = "KALIBRACJA DOTYKU";
    uiDotText(c, (SCR_W - uiDotTextWidth(title, 3)) / 2, 125, title, 3, C_TEXT);
    uiText(c, SCR_W / 2, 175, "Dotknij kolejno wskazanych rogów ekranu",
           C_LABEL, Align::Center);
  });
  lcd.calibrateTouch(cal, lcd.color888(0xFF, 0x4B, 0x1F),
                     lcd.color888(0, 0, 0), 20);
}

// Kalibracja wywołana z ekranu informacji: od razu działa i trafia do NVS
static void recalibrateTouch() {
  Serial.println("[DOTYK] Kalibracja z ekranu informacji");
  drawBanded(0, 0, SCR_W, SCR_H, [](Canvas &c) {
    uiFill(c, C_BLACK);
    uiText(c, SCR_W / 2, SCR_H / 2, "Puść ekran", C_TEXT, Align::Center);
  });
  waitTouchRelease();
  uint16_t cal[8];
  runTouchCalibration(cal);
  lcd.setTouchCalibrate(cal);
  Preferences prefs;
  prefs.begin("touch", false);
  prefs.putBytes("cal", cal, sizeof(cal));
  prefs.end();
  Serial.println("Zapisano kalibracje dotyku");
  waitTouchRelease(); // dotknięcie ostatniego rogu nie wciska przycisków
}

// Ekran powitalny: tytuł i wiersz opisu
static void drawSplash(const char *hint) {
  drawBanded(0, 0, SCR_W, SCR_H, [&](Canvas &c) {
    uiDotText(c, 24, 70, "STACJA", 7, C_TEXT);
    uiDotText(c, 24, 134, "POGODOWA", 4, C_TEXT);
    uiDot(c, 28, 200, 3.5f, C_ACCENT);
    uiText(c, 42, 200, hint, C_TEXT);
  });
}

// Pasek odliczania z kropek, left = pozostała część 0..1
static void drawHoldBar(float left) {
  static constexpr int DOTS = 54, PITCH = 8;
  drawBanded(24, 222, DOTS * PITCH, 8, [&](Canvas &c) {
    for (int i = 0; i < DOTS; i++)
      uiDot(c, i * PITCH + 3, 4, 2.4f,
            i < left * DOTS ? C_ACCENT : C_OFF);
  });
}

static void initTouch() {
  Preferences prefs;
  prefs.begin("touch", false);
  uint16_t cal[8];
  bool haveCal = prefs.getBytes("cal", cal, sizeof(cal)) == sizeof(cal);

  // Ekran startowy - przytrzymanie dotyku wymusza ponowną kalibrację
  drawSplash("Przytrzymaj ekran, aby skalibrować dotyk");

  // Okno na przytrzymanie, widoczne jako pasek postępu. Wystarczy kilka
  // odczytów dotyku w całym oknie - XPT2046 gubi pojedyncze próbki, a palec
  // przyłożony już przed startem też się liczy.
  static constexpr uint32_t HOLD_WINDOW_MS = 3000;
  static constexpr int HOLD_HITS = 3;
  bool forceCal = false;
  int hits = 0, samples = 0;
  uint32_t start = millis();
  for (uint32_t el; (el = millis() - start) < HOLD_WINDOW_MS;) {
    lgfx::touch_point_t tp;
    ++samples;
    if (lcd.getTouchRaw(&tp, 1)) {
      if (hits == 0)
        Serial.printf("[DOTYK] Start: raw x=%d y=%d z=%d\n", tp.x, tp.y,
                      tp.size);
      if (++hits >= HOLD_HITS) {
        forceCal = true;
        break;
      }
    }
    drawHoldBar(1 - (float)el / HOLD_WINDOW_MS);
    delay(20);
  }
  Serial.printf("[DOTYK] Okno kalibracji: %d/%d odczytow z dotykiem, "
                "kalibracja w NVS: %s -> %s\n",
                hits, samples, haveCal ? "tak" : "nie",
                forceCal || !haveCal ? "kalibracja" : "pominieta");

  if (!haveCal || forceCal) {
    if (forceCal) {
      drawSplash("Puść ekran");
      waitTouchRelease();
    }
    runTouchCalibration(cal);
    prefs.putBytes("cal", cal, sizeof(cal));
    Serial.println("Zapisano kalibracje dotyku");
  }
  lcd.setTouchCalibrate(cal);
  prefs.end();
}

// ---------------------------------------------------------------------------
// Jasność (zapisywana w NVS)

static void loadBrightness() {
  Preferences prefs;
  prefs.begin("display", true);
  uint8_t b = prefs.getUChar("bright", BASE_FIRST_BOOT);
  autoBright = prefs.getBool("auto", false);
  prefs.end();
  baseLevel = savedBase = brightness = b < BOOT_MIN ? BOOT_MIN : b;
}

static void saveAutoBright() {
  Preferences prefs;
  prefs.begin("display", false);
  prefs.putBool("auto", autoBright);
  prefs.end();
}

// ---------------------------------------------------------------------------
// Automatyczna jasność z fotorezystora

// Korekta jasności (w poziomach PWM) dla napięcia z fotorezystora
static int lightCorrection(int mv) {
  constexpr int MID_MV = (LIGHT_DARK_MV + LIGHT_BRIGHT_MV) / 2;
  int c = constrain(mv, LIGHT_DARK_MV, LIGHT_BRIGHT_MV);
  if (c >= MID_MV)
    return (c - MID_MV) * (AUTO_SWING / 2) / (LIGHT_BRIGHT_MV - MID_MV);
  // Ciemniej niż połowa: od poziomu bazowego (c = MID_MV) do AUTO_MIN
  // (c = LIGHT_DARK_MV); przy bazie poniżej AUTO_MIN korekta zerowa
  int drop = baseLevel > AUTO_MIN ? baseLevel - AUTO_MIN : 0;
  return -(MID_MV - c) * drop / (MID_MV - LIGHT_DARK_MV);
}

// Docelowa jasność: w trybie auto poziom bazowy + korekta, inaczej baza
static void updateTarget() {
  int t = baseLevel + (autoBright ? lightCorrection(lightUsedMv) : 0);
  autoTarget = constrain(t, autoBright ? AUTO_MIN : BRIGHT_MIN, 255);
}

// Napięcie z fotorezystora sprowadzone do "więcej światła = więcej mV"
static int readLightMv() {
  int mv = analogReadMilliVolts(PIN_LDR);
  return LIGHT_INVERTED ? 3300 - mv : mv;
}

static void lightBegin() {
  pinMode(PIN_LDR, INPUT); // GPIO 35: tylko wejście, bez pull-up/pull-down
  analogReadMilliVolts(PIN_LDR); // pierwszy odczyt konfiguruje pin jako ADC
  analogSetPinAttenuation(PIN_LDR, ADC_11db); // zakres ok. 0-3,1 V
  lightMv = readLightMv();
  lightUsedMv = (int)lightMv;
  updateTarget();
  brightness = autoTarget; // od razu właściwa jasność, bez przejścia
}

// Wywoływane co obieg loop(). Zwraca true, gdy jasność się zmieniła.
static bool lightLoop() {
  static uint32_t lastRead = 0, lastStep = 0;
  uint32_t now = millis();
  if (now - lastRead >= LIGHT_READ_MS) {
    lastRead = now;
    // Filtr dolnoprzepustowy (stała czasowa ok. 1 s) - pomija np. cień ręki
    lightMv += (readLightMv() - lightMv) * 0.1f;
    if (abs((int)lightMv - lightUsedMv) > LIGHT_HYST_MV) {
      lightUsedMv = (int)lightMv;
      updateTarget();
    }
  }
  if (brightness == autoTarget || now - lastStep < BRIGHT_STEP_MS)
    return false;
  lastStep = now;
  int diff = autoTarget - brightness;
  int step = diff / 8; // szybciej przy dużej różnicy, na końcu po 1
  if (step == 0)
    step = diff > 0 ? 1 : -1;
  brightness += step;
  lcd.setBrightness(brightness);
  return true;
}

// Zapis poziomu bazowego (po puszczeniu suwaka)
static void saveBase() {
  if (baseLevel == savedBase)
    return; // oszczędzamy flash - zapis tylko po zmianie
  Preferences prefs;
  prefs.begin("display", false);
  prefs.putUChar("bright", baseLevel);
  prefs.end();
  savedBase = baseLevel;
}

// ---------------------------------------------------------------------------
// Elementy ekranu

static const char *formatAge(char *buf, size_t n, const SensorData &d) {
  if (!d.valid) {
    snprintf(buf, n, "brak");
  } else if (d.ageUnknown) {
    snprintf(buf, n, "przed restartem");
  } else {
    uint32_t s = (millis() - d.rxMillis) / 1000;
    if (s < 60)
      snprintf(buf, n, "%lu s temu", (unsigned long)s);
    else if (s < 3600)
      snprintf(buf, n, "%lu min temu", (unsigned long)(s / 60));
    else
      snprintf(buf, n, "%lu h temu", (unsigned long)(s / 3600));
  }
  return buf;
}

static bool isStale(const SensorData &d) {
  return !d.valid || d.ageUnknown || millis() - d.rxMillis > DATA_TIMEOUT_MS;
}

static void drawHeader(const char *title, const SensorData &d) {
  drawBanded(0, 0, SCR_W, HEADER_H, [&](Canvas &c) {
    uiDotText(c, 14, 8, title, 3, C_TEXT);

    const char *status;
    uint32_t color = C_ACCENT;
    if (!d.valid) {
      status = "CZEKAM NA DANE";
    } else if (isStale(d)) {
      status = "BRAK DANYCH";
    } else {
      status = "ONLINE";
      color = C_TEXT;
    }
    const int x = SCR_W - 14, y = HEADER_H / 2;
    uiText(c, x, y, status, color, Align::Right);
    uiDot(c, x - uiTextWidth(status) - 11, y, 3.5f, color);
  });
}

static void drawFooter(const SensorData &d) {
  drawBanded(0, FOOTER_Y, SCR_W, FOOTER_H, [&](Canvas &c) {
    char buf[64], age[24];
    snprintf(buf, sizeof(buf), "Odczyt: %s", formatAge(age, sizeof(age), d));
    uiText(c, 14, FOOTER_H / 2, buf, C_LABEL);
    if (d.hasRssi)
      snprintf(buf, sizeof(buf), "Pakiety: %lu  RSSI: %d dBm",
               (unsigned long)d.packets, d.rssi);
    else
      snprintf(buf, sizeof(buf), "Pakiety: %lu", (unsigned long)d.packets);
    uiText(c, SCR_W - 14, FOOTER_H / 2, buf, C_LABEL, Align::Right);
  });
}

// Matryca kropek cols x rows wypełniona od lewej w pct procentach
// (akcent, gdy bateria jest prawie pusta)
static void dotBattery(Canvas &c, int x, int y, int cols, int rows, int pitch,
                       int pct, bool stale) {
  pct = constrain(pct, 0, 100);
  const int lit = (cols * rows * pct + 99) / 100;
  const uint32_t on = stale ? C_DIM : pct > 20 ? C_TEXT : C_ACCENT;
  for (int i = 0; i < cols * rows; i++)
    uiDot(c, x + i / rows * pitch, y + (rows - 1 - i % rows) * pitch,
          pitch * 0.36f, i < lit ? on : C_OFF);
}

// Średnie z ostatnich 24 h w SPARK_BINS przedziałach (miniwykresy kafelków)
static constexpr int SPARK_BINS = 12;
struct Spark {
  float v[SPARK_BINS];
  bool ok[SPARK_BINS];
  float lo, hi;
  int last; // ostatni przedział z danymi, -1 = brak danych
};
static void loadSpark(uint8_t flag, float minSpan, Spark &sp);

// Miniwykres z kropek: temperatura w ostatniej dobie
static void drawSparkLine(Canvas &c, const Spark &sp, int x, int y, int w,
                          int h, bool stale) {
  const float dx = (float)w / (SPARK_BINS - 1);
  if (sp.last < 0) { // brak danych - zgaszona linia
    DotPath p(c, 5, 1.4f);
    p.moveTo(x, y + h / 2, C_OFF);
    p.lineTo(x + w, y + h / 2, C_OFF);
    return;
  }
  auto yOf = [&](int i) {
    return y + h - (sp.v[i] - sp.lo) / (sp.hi - sp.lo) * h;
  };
  const uint32_t color = stale ? C_DIM : C_TEXT;
  DotPath p(c, 4.5f, 1.3f);
  for (int i = 0; i <= sp.last; i++) {
    if (!sp.ok[i])
      continue;
    if (i && sp.ok[i - 1])
      p.lineTo(x + i * dx, yOf(i), color);
    else
      p.moveTo(x + i * dx, yOf(i), color);
  }
  if (!stale) {
    const float ex = x + sp.last * dx, ey = yOf(sp.last);
    uiDot(c, ex, ey, 2.6f, C_ACCENT);
    uiRing(c, ex, ey, 6, 1.2f, C_ACCENT);
  }
}

// Miniwykres słupkowy z kropek: ciśnienie w ostatniej dobie
static void drawSparkBars(Canvas &c, const Spark &sp, int x, int y, int pitch,
                          int rows, bool stale) {
  for (int i = 0; i < SPARK_BINS; i++) {
    int lit = 0;
    if (sp.ok[i])
      lit = 1 + (int)lroundf((sp.v[i] - sp.lo) / (sp.hi - sp.lo) * (rows - 1));
    const uint32_t on = stale ? C_DIM : i == sp.last ? C_ACCENT : C_TEXT;
    for (int r = 0; r < rows; r++)
      uiDot(c, x + i * pitch, y + (rows - 1 - r) * pitch, pitch * 0.36f,
            r < lit ? on : C_OFF);
  }
}

// Wskaźnik pierścieniowy z kroplą w środku: wilgotność 0..100 %
static void drawHumidityRing(Canvas &c, int cx, int cy, int r, int pct,
                             bool stale) {
  static constexpr int DOTS = 36;
  const int lit = (constrain(pct, 0, 100) * DOTS + 50) / 100;
  for (int i = 0; i < DOTS; i++) {
    const float a = i * 2 * (float)M_PI / DOTS;
    uint32_t color = C_OFF;
    if (i < lit)
      color = stale ? C_DIM : i >= lit - 4 ? C_ACCENT : C_TEXT;
    uiDot(c, cx + r * sinf(a), cy - r * cosf(a), 1.8f, color);
  }
  static const uint8_t DROP[9] = {0x08, 0x08, 0x14, 0x14, 0x22,
                                  0x41, 0x41, 0x22, 0x1C};
  for (int row = 0; row < 9; row++)
    for (int col = 0; col < 7; col++)
      if (DROP[row] >> col & 1)
        uiDot(c, cx + (col - 3) * 3, cy + (row - 4) * 3, 1.1f,
              stale ? C_DIM : C_TEXT);
}

// Kafelek z pojedynczym pomiarem. visual(c) rysuje grafikę po prawej stronie.
template <class F>
static void drawTile(int col, int row, const char *label, const char *value,
                     const char *unit, bool stale, F &&visual) {
  drawBanded(TILE_X[col], TILE_Y[row], TILE_W, TILE_H, [&](Canvas &c) {
    uiCard(c, 0, 0, TILE_W, TILE_H, CARD_R);
    char num[4];
    snprintf(num, sizeof(num), "%02d", row * 2 + col + 1);
    uiText(c, 14, 17, num, C_LABEL);
    uiText(c, 38, 17, label, C_TEXT);
    uiDotText(c, 14, 36, value, 5, stale ? C_DIM : C_TEXT);
    uiText(c, 14, 89, unit, C_LABEL);
    visual(c);
  });
}

static void drawMainTiles(const SensorData &d) {
  char v[16], unit[24];
  const bool stale = isStale(d);
  static Spark sp;

  if (d.hasT)
    snprintf(v, sizeof(v), "%.1f", d.t);
  else
    strcpy(v, "---");
  loadSpark(HF_T, 2, sp);
  drawTile(0, 0, "TEMPERATURA", v, UI_DEG "C", stale, [&](Canvas &c) {
    drawSparkLine(c, sp, 156, 40, 56, 44, stale);
  });

  if (d.hasH)
    snprintf(v, sizeof(v), "%d", d.h);
  else
    strcpy(v, "---");
  drawTile(1, 0, "WILGOTNOŚĆ", v, "%", stale, [&](Canvas &c) {
    drawHumidityRing(c, 182, 57, 34, d.hasH ? d.h : 0, stale);
  });

  if (d.hasP)
    snprintf(v, sizeof(v), "%d", d.p);
  else
    strcpy(v, "---");
  loadSpark(HF_P, 4, sp);
  drawTile(0, 1, "CIŚNIENIE", v, "hPa", stale, [&](Canvas &c) {
    drawSparkBars(c, sp, 157, 36, 5, 11, stale);
  });

  if (d.hasBat) {
    snprintf(v, sizeof(v), "%d", d.bat);
    snprintf(unit, sizeof(unit), "%%  %.2f V", d.batV);
  } else {
    strcpy(v, "---");
    strcpy(unit, "%");
  }
  drawTile(1, 1, "BATERIA NADAJNIKA", v, unit, stale, [&](Canvas &c) {
    dotBattery(c, 147, 41, 12, 5, 6, d.hasBat ? d.bat : 0, stale);
  });
}

// Zmiana napięcia baterii w ciągu ostatnich 24 h (z historii). Liczona
// tylko przy wejściu na ekran i po nowym pakiecie - nie co sekundę.
static bool batTrendValid = false;
static int batTrendMv = 0;
static uint32_t batTrendSpan = 0; // s między skrajnymi odczytami

static void updateBatteryTrend() {
  batTrendValid = false;
  time_t now = timeNow();
  uint16_t n = historyCount();
  if (!now || n == 0)
    return;
  HistoryEntry e, newest, oldest;
  bool haveNewest = false, haveOldest = false;
  for (int i = n - 1, scanned = 0; i >= 0 && scanned < 1000; i--, scanned++) {
    if (!historyGet(i, e) || (e.flags & HF_UPTIME) || !(e.flags & HF_BAT))
      continue;
    if ((uint32_t)now - e.time > CHART_SPAN_S)
      break;
    if (!haveNewest)
      newest = e, haveNewest = true;
    oldest = e, haveOldest = true;
  }
  if (!haveNewest || !haveOldest || newest.time - oldest.time < 3600)
    return; // za krótki okres, żeby mówić o trendzie
  batTrendMv = (int)newest.batMv - (int)oldest.batMv;
  batTrendSpan = newest.time - oldest.time;
  batTrendValid = true;
}

static void drawInfoRow(Canvas &c, int row, const char *label,
                        const char *value, uint32_t valueColor = C_TEXT) {
  const int y = INFO_ROW0 + row * INFO_ROW_H;
  uiText(c, 22, y, label, C_LABEL);
  uiText(c, 200, y, value, valueColor);
}

static bool calPressed = false; // przycisk kalibracji jest przytrzymywany

// Punkt ekranu w przycisku kalibracji - z dużym zapasem, bo przycisk musi
// dać się trafić także przy złej kalibracji
static bool inCalButton(int32_t x, int32_t y) {
  return x >= CAL_X - 16 && y >= HEADER_H + CAL_Y - 16 && y < SLIDER_Y - 16;
}

static void drawInfo(const SensorData &d) {
  drawBanded(0, HEADER_H, SCR_W, INFO_H, [&](Canvas &c) {
    char buf[48];
    uiCard(c, MARGIN, 0, SCR_W - 2 * MARGIN, INFO_H - 4, CARD_R);
    bool stale = isStale(d);

    // Stan baterii nadajnika
    if (d.hasBat) {
      snprintf(buf, sizeof(buf), "%d %%", d.bat);
      drawInfoRow(c, 0, "Bateria nadajnika", buf,
                  stale ? C_DIM : d.bat > 20 ? C_TEXT : C_ACCENT);
      dotBattery(c, 262, INFO_ROW0 - 4, 40, 3, 5, d.bat, stale);

      int len = snprintf(buf, sizeof(buf), "%.2f V", d.batV);
      if (batTrendValid)
        snprintf(buf + len, sizeof(buf) - len, "  (%+.2f V / %lu h)",
                 batTrendMv / 1000.0f,
                 (unsigned long)((batTrendSpan + 1800) / 3600));
      drawInfoRow(c, 1, "Napięcie baterii", buf);
    } else {
      drawInfoRow(c, 0, "Bateria nadajnika", "---");
      drawInfoRow(c, 1, "Napięcie baterii", "---");
    }
    char age[24];
    drawInfoRow(c, 2, "Ostatni odczyt", formatAge(age, sizeof(age), d),
                stale ? C_ACCENT : C_TEXT);

    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", ownMac[0],
             ownMac[1], ownMac[2], ownMac[3], ownMac[4], ownMac[5]);
    drawInfoRow(c, 3, "MAC odbiornika", buf);
    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X  (kanał %d)",
             SENDER_MAC[0], SENDER_MAC[1], SENDER_MAC[2], SENDER_MAC[3],
             SENDER_MAC[4], SENDER_MAC[5], ESPNOW_CHANNEL);
    drawInfoRow(c, 4, "MAC nadajnika", buf);
    snprintf(buf, sizeof(buf), "%d mV  (korekta %+d%%)", (int)lightMv,
             lightCorrection((int)lightMv) * 100 / 255);
    drawInfoRow(c, 5, "Czujnik światła", buf);
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)d.packets);
    drawInfoRow(c, 6, "Odebrane pakiety", buf);
    if (d.hasRssi)
      snprintf(buf, sizeof(buf), "%d dBm", d.rssi);
    else
      strcpy(buf, "---");
    drawInfoRow(c, 7, "Ostatni RSSI", buf);
    uint32_t up = millis() / 1000;
    snprintf(buf, sizeof(buf), "%lu d %02lu:%02lu:%02lu",
             (unsigned long)(up / 86400), (unsigned long)(up / 3600 % 24),
             (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));
    drawInfoRow(c, 8, "Czas pracy", buf);
    snprintf(buf, sizeof(buf), "%lu kB",
             (unsigned long)(ESP.getFreeHeap() / 1024));
    drawInfoRow(c, 9, "Wolna pamięć", buf);

    uiOutline(c, CAL_X, CAL_Y, CAL_W, CAL_H, CAL_H / 2,
              calPressed ? C_ACCENT : C_DIM);
    uiText(c, CAL_X + CAL_W / 2, CAL_Y + CAL_H / 2, "KALIBRACJA",
           calPressed ? C_ACCENT : C_TEXT, Align::Center);
    uiText(c, CAL_X + CAL_W / 2, CAL_Y + CAL_H + 14, "przytrzymaj 1 s",
           C_LABEL, Align::Center);
  });
}

// ---------------------------------------------------------------------------
// Wykresy dobowe (ostatnie 24 h z historii)

struct MetricInfo {
  const char *title;
  const char *unit;
  int decimals; // miejsca po przecinku w podsumowaniu
  uint8_t flag; // HF_*
  // Szerokość wygładzania [s] (sigma jądra Gaussa), 0 = bez wygładzania.
  // Wilgotność i ciśnienie są zapisywane w pełnych jednostkach - bez
  // wygładzania powolna zmiana wygląda jak schodki co 1 %/1 hPa.
  uint16_t smoothS;
  bool negAccent; // wartości ujemne w kolorze akcentu
};

static const MetricInfo METRICS[3] = {
    {"TEMPERATURA 24H", UI_DEG "C", 1, HF_T, 0, true},
    {"WILGOTNOŚĆ 24H", "%", 0, HF_H, 30 * 60, false},
    {"CIŚNIENIE 24H", "hPa", 0, HF_P, 60 * 60, false},
};

struct ChartPoint {
  uint32_t t;
  float v;
};
// Nadajnik wysyła co 15 min (96 odczytów na dobę) - zapas na częstsze pakiety
static constexpr int CHART_MAX_POINTS = 400;
static ChartPoint chartPts[CHART_MAX_POINTS];
static float chartFit[CHART_MAX_POINTS]; // wartości po wygładzeniu
static uint32_t chartEnd = 0; // prawa krawędź narysowanego wykresu (0 = brak)

// Koniec osi czasu: najbliższa pełna godzina po "now" (oś od pełnej godziny)
static uint32_t chartEndFor(time_t now) {
  return now ? ((uint32_t)now / 3600 + 1) * 3600 : 0;
}

// Wczytuje odczyty z przedziału [from, to] - od najstarszego.
static int loadChartPoints(uint8_t flag, uint32_t from, uint32_t to) {
  int n = 0;
  HistoryEntry e;
  for (int i = historyCount() - 1, scanned = 0;
       i >= 0 && n < CHART_MAX_POINTS && scanned < 1000; i--, scanned++) {
    if (!historyGet(i, e) || (e.flags & HF_UPTIME)) // bez znacznika czasu
      continue;
    if (e.time < from)
      break;
    if (e.time > to || !(e.flags & flag))
      continue;
    // Czas musi ściśle rosnąć: dwa odczyty z tej samej sekundy (powtórzony
    // pakiet) dałyby dzielenie przez zero w curveSlopes() i współrzędne NaN
    if (n && e.time >= chartPts[n - 1].t)
      continue;
    float v = flag == HF_T ? e.t10 / 10.0f : (flag == HF_H ? e.h : e.p);
    chartPts[n++] = {e.time, v};
  }
  std::reverse(chartPts, chartPts + n);
  return n;
}

// Korzysta z chartPts - wykres dobowy i tak wczytuje punkty przed rysowaniem
static void loadSpark(uint8_t flag, float minSpan, Spark &sp) {
  int cnt[SPARK_BINS] = {};
  sp = {};
  sp.last = -1;
  const uint32_t now = (uint32_t)timeNow();
  if (!now)
    return;
  const uint32_t from = now - CHART_SPAN_S;
  const int n = loadChartPoints(flag, from, now);
  for (int i = 0; i < n; i++) {
    const int b = std::min((int)((chartPts[i].t - from) /
                                 (CHART_SPAN_S / SPARK_BINS)),
                           SPARK_BINS - 1);
    sp.v[b] += chartPts[i].v;
    cnt[b]++;
  }
  for (int b = 0; b < SPARK_BINS; b++) {
    if (!cnt[b])
      continue;
    sp.v[b] /= cnt[b];
    sp.ok[b] = true;
    sp.lo = sp.last < 0 ? sp.v[b] : std::min(sp.lo, sp.v[b]);
    sp.hi = sp.last < 0 ? sp.v[b] : std::max(sp.hi, sp.v[b]);
    sp.last = b;
  }
  const float pad = (minSpan - (sp.hi - sp.lo)) / 2;
  if (pad > 0) // małe wahania nie wypełniają całej wysokości
    sp.lo -= pad, sp.hi += pad;
}

// Przerwa w danych: między odczytami brakuje co najmniej jednego pakietu
static constexpr uint32_t CHART_GAP_S = DATA_TIMEOUT_MS / 1000;

static bool linked(int i) { // czy odczyt i łączy się z i+1
  return chartPts[i + 1].t - chartPts[i].t <= CHART_GAP_S;
}

// Wygładzanie lokalną regresją liniową z wagami Gaussa (w obrębie ciągłego
// fragmentu danych). W odróżnieniu od średniej kroczącej nie opóźnia
// krzywej na końcach - ostatni punkt nadąża za bieżącym trendem.
static void smoothChart(int n, uint32_t sigmaS) {
  if (!sigmaS) {
    for (int i = 0; i < n; i++)
      chartFit[i] = chartPts[i].v;
    return;
  }
  const float sigmaH = sigmaS / 3600.0f;
  for (int seg0 = 0; seg0 < n;) {
    int seg1 = seg0; // ostatni punkt fragmentu
    while (seg1 + 1 < n && linked(seg1))
      seg1++;
    for (int i = seg0; i <= seg1; i++) {
      float sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
      for (int j = seg0; j <= seg1; j++) {
        const float x = ((int32_t)(chartPts[j].t - chartPts[i].t)) / 3600.0f;
        const float z = x / sigmaH;
        if (z < -3 || z > 3)
          continue;
        const float w = expf(-0.5f * z * z);
        const float y = chartPts[j].v;
        sw += w, sx += w * x, sy += w * y, sxx += w * x * x, sxy += w * x * y;
      }
      const float det = sw * sxx - sx * sx;
      chartFit[i] =
          det > 1e-4f * sw * sw ? (sxx * sy - sx * sxy) / det : sy / sw;
    }
    seg0 = seg1 + 1;
  }
}

// Nachylenia dla monotonicznej interpolacji sześciennej (Fritsch-Carlson):
// krzywa przechodzi przez punkty i nie tworzy fałszywych ekstremów.
static void curveSlopes(const float *x, const float *y, int n, float *m) {
  if (n < 2) {
    m[0] = 0;
    return;
  }
  float dPrev = (y[1] - y[0]) / (x[1] - x[0]);
  m[0] = dPrev;
  for (int i = 1; i < n - 1; i++) {
    const float h0 = x[i] - x[i - 1], h1 = x[i + 1] - x[i];
    const float d = (y[i + 1] - y[i]) / h1;
    if (dPrev * d <= 0) {
      m[i] = 0; // lokalne ekstremum - płasko, bez przestrzeliwania
    } else {    // ważona średnia harmoniczna nachyleń sąsiednich odcinków
      const float w1 = 2 * h1 + h0, w2 = h1 + 2 * h0;
      m[i] = (w1 + w2) / (w1 / dPrev + w2 / d);
    }
    dPrev = d;
  }
  m[n - 1] = dPrev;
}

// Napis wyśrodkowany w obszarze wykresu
static void chartMessage(Canvas &c, const char *line1, const char *line2) {
  const int x = SCR_W / 2, y = (PLOT_T + PLOT_B) / 2;
  uiText(c, x, y - 10, line1, C_TEXT, Align::Center);
  if (line2)
    uiText(c, x, y + 10, line2, C_LABEL, Align::Center);
}

// Kropkowane linie siatki (pojedyncze piksele co 4 px)
static void gridH(Canvas &c, int y, uint32_t color) {
  for (int x = PLOT_L; x <= PLOT_R; x += 4)
    c.set(x, y, color);
}
static void gridV(Canvas &c, int x, uint32_t color) {
  for (int y = PLOT_B; y >= PLOT_T; y -= 4)
    c.set(x, y, color);
}

// Rysuje wykres z n punktów wczytanych już do chartPts/chartFit. Wywoływane
// raz na każdy pas ekranu (drawBanded), więc bez wczytywania danych.
static void renderChart(Canvas &c, const MetricInfo &m, uint32_t start,
                        int n) {
  uiCard(c, MARGIN, 0, SCR_W - 2 * MARGIN, CHART_H - 4, CARD_R);
  if (!chartEnd) {
    chartMessage(c, "Zegar niezsynchronizowany",
                 "wykres dostępny po synchronizacji NTP");
    return;
  }

  // Zakres osi Y: pełne jednostki obejmujące wszystkie odczyty, min. 2
  // jednostki
  int lo = 0, hi = 0;
  float vmin = 0, vmax = 0;
  if (n) {
    vmin = vmax = chartPts[0].v;
    float fmin = chartFit[0], fmax = chartFit[0];
    for (int i = 1; i < n; i++) {
      vmin = std::min(vmin, chartPts[i].v);
      vmax = std::max(vmax, chartPts[i].v);
      fmin = std::min(fmin, chartFit[i]);
      fmax = std::max(fmax, chartFit[i]);
    }
    // Zakres z odczytów i krzywej (regresja może minimalnie wyjść poza odczyty)
    lo = (int)floorf(std::min(vmin, fmin));
    hi = (int)ceilf(std::max(vmax, fmax));
    while (hi - lo < 2) {
      hi++;
      if (hi - lo < 2)
        lo--;
    }

    // Nad wykresem: bieżąca wartość, po prawej minimum i maksimum
    char buf[16];
    snprintf(buf, sizeof(buf), "%.*f", m.decimals, chartPts[n - 1].v);
    const int x = uiDotText(c, 20, 13, buf, 4, C_TEXT);
    uiText(c, x + 8, 34, m.unit, C_LABEL);
    snprintf(buf, sizeof(buf), "%.*f", m.decimals, vmin);
    uiText(c, 270, 27, "MIN", C_LABEL);
    uiDotText(c, 300, 20, buf, 2, C_TEXT);
    snprintf(buf, sizeof(buf), "%.*f", m.decimals, vmax);
    uiText(c, 370, 27, "MAX", C_LABEL);
    uiDotText(c, 400, 20, buf, 2, C_TEXT);
  }

  const float pxPerUnit = n ? (float)(PLOT_B - PLOT_T) / (hi - lo) : 0;
  const float pxPerSec = (float)(PLOT_R - PLOT_L) / CHART_SPAN_S;

  // Siatka pozioma co 1 jednostkę, opisy co 1/2/5/10... jednostek - tak,
  // żeby się nie nakładały
  if (n) {
    static const int STEPS[] = {1, 2, 5, 10, 20, 50, 100};
    int labelStep = STEPS[6];
    for (int st : STEPS)
      if (st * pxPerUnit >= 16) {
        labelStep = st;
        break;
      }
    const bool everyUnit = pxPerUnit >= 6;
    for (int v = lo; v <= hi; v++) {
      const bool major = v % labelStep == 0;
      if (!major && !everyUnit)
        continue;
      const int y = lroundf(PLOT_B - (v - lo) * pxPerUnit);
      gridH(c, y, major ? C_DIM : C_OFF);
      if (major) {
        char lb[8];
        snprintf(lb, sizeof(lb), "%d", v);
        uiText(c, PLOT_L - 7, y, lb, C_LABEL, Align::Right);
      }
    }
  }

  // Siatka pionowa co 1 h, opis co 2 h; o północy data zamiast godziny
  for (int h = 0; h <= 24; h++) {
    const uint32_t t = start + h * 3600;
    const time_t tt = t;
    struct tm lt;
    localtime_r(&tt, &lt);
    const int x = lroundf(PLOT_L + h * 3600 * pxPerSec);
    const bool midnight = lt.tm_hour == 0;
    gridV(c, x, midnight ? C_LABEL : lt.tm_hour % 2 ? C_OFF : C_DIM);
    if (lt.tm_hour % 2 == 0) {
      char lb[8];
      if (midnight)
        snprintf(lb, sizeof(lb), "%d.%02d", lt.tm_mday, lt.tm_mon + 1);
      else
        snprintf(lb, sizeof(lb), "%d", lt.tm_hour);
      uiText(c, x, PLOT_B + 13, lb, midnight ? C_TEXT : C_LABEL, Align::Center);
    }
  }

  if (!n) {
    chartMessage(c, "Brak odczytów z ostatnich 24 h", nullptr);
    return;
  }

  // Płynna krzywa z kropek przez wygładzone punkty, osobno dla każdego
  // ciągłego fragmentu - przerwa, gdy między odczytami brakuje pakietów
  static float px[CHART_MAX_POINTS], py[CHART_MAX_POINTS],
      slope[CHART_MAX_POINTS];
  for (int i = 0; i < n; i++) {
    px[i] = PLOT_L + (int32_t)(chartPts[i].t - start) * pxPerSec;
    py[i] = PLOT_B - (chartFit[i] - lo) * pxPerUnit;
  }
  // Kolor zależny od znaku wartości: punkt poniżej linii zera (większe y)
  // oznacza wartość ujemną
  const float zeroY = PLOT_B + lo * pxPerUnit;
  auto colorAt = [&](float y) {
    return m.negAccent && y > zeroY ? C_ACCENT : C_TEXT;
  };
  DotPath path(c, 5, 1.6f);
  for (int seg0 = 0; seg0 < n;) {
    int seg1 = seg0;
    while (seg1 + 1 < n && linked(seg1))
      seg1++;
    curveSlopes(px + seg0, py + seg0, seg1 - seg0 + 1, slope + seg0);
    path.moveTo(px[seg0], py[seg0], colorAt(py[seg0]));
    for (int i = seg0; i < seg1; i++) {
      const float h = px[i + 1] - px[i];
      const int steps = std::max(1, (int)(h / 2)); // odcinki co ok. 2 px
      for (int k = 1; k <= steps; k++) {
        const float u = (float)k / steps, u2 = u * u, u3 = u2 * u;
        const float y =
            (2 * u3 - 3 * u2 + 1) * py[i] + (u3 - 2 * u2 + u) * h * slope[i] +
            (-2 * u3 + 3 * u2) * py[i + 1] + (u3 - u2) * h * slope[i + 1];
        path.lineTo(px[i] + u * h, y, colorAt(y));
      }
    }
    seg0 = seg1 + 1;
  }
  uiDot(c, px[n - 1], py[n - 1], 3.2f, C_ACCENT);
  uiRing(c, px[n - 1], py[n - 1], 7, 1.4f, C_ACCENT);
}

static void drawChart(const MetricInfo &m) {
  chartEnd = chartEndFor(timeNow());
  const uint32_t start = chartEnd - CHART_SPAN_S;
  int n = 0;
  if (chartEnd) {
    n = loadChartPoints(m.flag, start, chartEnd);
    if (n)
      smoothChart(n, m.smoothS);
  }
  drawBanded(0, HEADER_H, SCR_W, CHART_H,
             [&](Canvas &c) { renderChart(c, m, start, n); });
}

// ---------------------------------------------------------------------------
// Zegar stołowy (cały ekran, bez nagłówka i paska przycisków)

// Cyfry 7x15 z kropek w kroju komputerowym (jak font terminala / VGA:
// kreski grubości 2 kropek). Wiersze od góry, bit 6 = lewa kolumna.
static constexpr int CLK_W = 7, CLK_ROWS = 15;
static constexpr int CLK_DASH = 10; // indeks kreski (brak czasu)
static const uint8_t CLOCK_FONT[11][CLK_ROWS] = {
    {0x3E, 0x7F, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63,
     0x63, 0x63, 0x7F, 0x3E},
    {0x0C, 0x1C, 0x3C, 0x6C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C,
     0x0C, 0x0C, 0x3F, 0x3F},
    {0x3E, 0x7F, 0x63, 0x63, 0x03, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60,
     0x60, 0x60, 0x7F, 0x7F},
    {0x3E, 0x7F, 0x63, 0x03, 0x03, 0x03, 0x1E, 0x1E, 0x03, 0x03, 0x03,
     0x03, 0x63, 0x7F, 0x3E},
    {0x06, 0x0E, 0x1E, 0x1E, 0x36, 0x36, 0x66, 0x66, 0x66, 0x7F, 0x7F,
     0x06, 0x06, 0x06, 0x06},
    {0x7F, 0x7F, 0x60, 0x60, 0x60, 0x7E, 0x7F, 0x03, 0x03, 0x03, 0x03,
     0x03, 0x63, 0x7F, 0x3E},
    {0x1E, 0x3E, 0x70, 0x60, 0x60, 0x60, 0x7E, 0x7F, 0x63, 0x63, 0x63,
     0x63, 0x63, 0x7F, 0x3E},
    {0x7F, 0x7F, 0x63, 0x03, 0x03, 0x06, 0x06, 0x0C, 0x0C, 0x0C, 0x18,
     0x18, 0x18, 0x18, 0x18},
    {0x3E, 0x7F, 0x63, 0x63, 0x63, 0x63, 0x7F, 0x3E, 0x7F, 0x63, 0x63,
     0x63, 0x63, 0x7F, 0x3E},
    {0x3E, 0x7F, 0x63, 0x63, 0x63, 0x63, 0x63, 0x7F, 0x3F, 0x03, 0x03,
     0x03, 0x07, 0x3E, 0x3C},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00},
};
static constexpr int CLK_PITCH = 13;
static constexpr int CLK_COLS = 34; // GG:MM - 4 cyfry, dwukropek i odstępy
static constexpr int CLK_X = (SCR_W - CLK_COLS * CLK_PITCH) / 2;
static constexpr int CLK_Y = 30;
static constexpr int CLK_TEMP_Y = 272; // środek wiersza z temperaturą
static int clockShown = -1; // narysowana minuta doby, -1 = brak czasu

// Minuta doby czasu lokalnego lub -1, gdy zegar nie jest zsynchronizowany
static int clockMinute() {
  const time_t now = timeNow();
  if (!now)
    return -1;
  struct tm lt;
  localtime_r(&now, &lt);
  return lt.tm_hour * 60 + lt.tm_min;
}

// Symbol temperatury: termometr z kropek 7x13 (słupek w kolorze akcentu)
static constexpr int THERMO_PITCH = 3;
static constexpr int THERMO_W = 7 * THERMO_PITCH;
static void drawThermometer(Canvas &c, int x, int cy, bool stale) {
  static const uint8_t GLASS[13] = {0x1C, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
                                    0x22, 0x41, 0x41, 0x41, 0x22, 0x1C};
  static const uint8_t FILL[13] = {0,    0,    0,    0,    0x08, 0x08, 0x08,
                                   0x08, 0x08, 0x1C, 0x1C, 0,    0};
  for (int row = 0; row < 13; row++)
    for (int col = 0; col < 7; col++) {
      const bool fill = FILL[row] >> col & 1;
      if (fill || (GLASS[row] >> col & 1))
        uiDot(c, x + col * THERMO_PITCH + 1, cy + (row - 6) * THERMO_PITCH,
              1.2f, stale ? C_DIM : fill ? C_ACCENT : C_TEXT);
    }
}

// Pulsujący dwukropek: jasność kropek zmienia się płynnie (sinusoida) między
// C_OFF a kolorem akcentu
static constexpr uint32_t COLON_PERIOD_MS = 2000; // czas jednego pulsu
static constexpr uint32_t COLON_FRAME_MS = 40;    // 25 klatek/s
static constexpr int COLON_COL = 16, COLON_ROW = 4; // lewa górna kropka
static constexpr int COLON_X = CLK_X + COLON_COL * CLK_PITCH;
static constexpr int COLON_Y = CLK_Y + COLON_ROW * CLK_PITCH;
static constexpr int COLON_W = 2 * CLK_PITCH, COLON_H = 7 * CLK_PITCH;

static uint32_t colonColor() {
  const float phase = (float)(millis() % COLON_PERIOD_MS) / COLON_PERIOD_MS;
  const float k = 0.5f + 0.5f * cosf(phase * 2 * (float)M_PI);
  uint32_t color = 0;
  for (int shift : {16, 8, 0}) {
    const int from = C_OFF >> shift & 0xFF, to = C_ACCENT >> shift & 0xFF;
    color |= (uint32_t)(from + (int)((to - from) * k)) << shift;
  }
  return color;
}

// (x, y) = lewy górny róg dwukropka we współrzędnych obszaru
static void colonDots(Canvas &c, int x, int y, uint32_t color) {
  for (int row : {0, 1, 5, 6})
    for (int col : {0, 1})
      uiDot(c, x + col * CLK_PITCH + CLK_PITCH / 2,
            y + row * CLK_PITCH + CLK_PITCH / 2, CLK_PITCH * 0.42f, color);
}

// Klatka animacji: odświeża tylko dwukropek (z kawałkiem karty pod nim)
static void drawColon() {
  const uint32_t color = colonColor(); // jeden kolor dla wszystkich pasów
  drawBanded(COLON_X, COLON_Y, COLON_W, COLON_H, [&](Canvas &c) {
    uiCard(c, MARGIN - COLON_X, MARGIN - COLON_Y, SCR_W - 2 * MARGIN,
           SCR_H - 2 * MARGIN, CARD_R);
    colonDots(c, 0, 0, color);
  });
}

static void drawClock(const SensorData &d) {
  clockShown = clockMinute();
  int digits[4] = {CLK_DASH, CLK_DASH, CLK_DASH, CLK_DASH};
  if (clockShown >= 0) {
    const int h = clockShown / 60, m = clockShown % 60;
    digits[0] = h / 10, digits[1] = h % 10;
    digits[2] = m / 10, digits[3] = m % 10;
  }
  char temp[16];
  if (d.hasT)
    snprintf(temp, sizeof(temp), "%.1f" UI_DEG "C", d.t);
  else
    strcpy(temp, "---");
  const bool stale = isStale(d);
  const uint32_t colon = colonColor();

  drawBanded(0, 0, SCR_W, SCR_H, [&](Canvas &c) {
    uiCard(c, MARGIN, MARGIN, SCR_W - 2 * MARGIN, SCR_H - 2 * MARGIN, CARD_R);
    auto dot = [&](int col, int row, uint32_t color) {
      uiDot(c, CLK_X + col * CLK_PITCH + CLK_PITCH / 2,
            CLK_Y + row * CLK_PITCH + CLK_PITCH / 2, CLK_PITCH * 0.42f, color);
    };
    static const int DIGIT_COL[4] = {0, 8, 19, 27};
    for (int i = 0; i < 4; i++)
      for (int row = 0; row < CLK_ROWS; row++)
        for (int col = 0; col < CLK_W; col++)
          if (CLOCK_FONT[digits[i]][row] >> (CLK_W - 1 - col) & 1)
            dot(DIGIT_COL[i] + col, row, clockShown < 0 ? C_DIM : C_TEXT);
    colonDots(c, COLON_X, COLON_Y, colon);

    // Termometr i temperatura, wyśrodkowane razem
    static constexpr int PITCH = 4, GAP = 12;
    const int x =
        (SCR_W - THERMO_W - GAP - uiDotTextWidth(temp, PITCH)) / 2;
    drawThermometer(c, x, CLK_TEMP_Y, stale);
    uiDotText(c, x + THERMO_W + GAP, CLK_TEMP_Y - 7 * PITCH / 2, temp, PITCH,
              stale ? C_DIM : C_TEXT);
  });
}

// ---------------------------------------------------------------------------
// Dolny pasek przycisków

// Lewa krawędź przycisku i (dla i = SCREEN_COUNT - koniec paska). Szerokość
// zależy od długości napisu - przy równych "ODCZYTY" by się nie zmieściło.
static int navX(int i) {
  int chars = 0, before = 0;
  for (int k = 0; k < SCREEN_COUNT; k++) {
    const int n = uiTextWidth(NAV_LABELS[k]);
    chars += n;
    if (k < i)
      before += n;
  }
  return MARGIN + before + i * (SCR_W - MARGIN - chars) / SCREEN_COUNT;
}

static void drawNav() {
  drawBanded(0, NAV_Y, SCR_W, NAV_H, [&](Canvas &c) {
    for (int i = 0; i < SCREEN_COUNT; i++) {
      const bool active = i == (int)screen;
      const int x = navX(i);
      const int w = navX(i + 1) - MARGIN - x;
      const int cx = x + w / 2;
      uiCard(c, x, 2, w, NAV_H - 8, 8, active);
      const int y = 2 + (NAV_H - 8) / 2;
      if (active) { // napis z kropką akcentu, wyśrodkowane razem
        uiDot(c, cx - uiTextWidth(NAV_LABELS[i]) / 2 - 5, y, 3, C_ACCENT);
        uiText(c, cx + 6, y, NAV_LABELS[i], C_TEXT, Align::Center);
      } else {
        uiText(c, cx, y, NAV_LABELS[i], C_LABEL, Align::Center);
      }
    }
  });
}

// Przycisk paska pod punktem dotyku lub -1. Pasek łapie też kilka pikseli
// nad sobą - kalibracja przy krawędzi bywa niedokładna.
static int navButtonAt(int32_t x, int32_t y) {
  if (y < NAV_Y - 8)
    return -1;
  int i = 0;
  while (i < SCREEN_COUNT - 1 && x >= navX(i + 1) - MARGIN / 2)
    i++;
  return i;
}

// Pas suwaka z zapasem w górę (kalibracja bywa niedokładna); poniżej
// zaczyna się pasek przycisków.
static bool inSlider(int32_t y) { return y >= SLIDER_Y - 16 && y < NAV_Y - 8; }

static bool inAutoButton(int32_t x) { return x >= AUTO_X - 10; }

static uint8_t sliderXToLevel(int32_t x) {
  if (x <= TRACK_X0)
    return BRIGHT_MIN;
  if (x >= TRACK_X1)
    return 255;
  return BRIGHT_MIN +
         (x - TRACK_X0) * (255 - BRIGHT_MIN) / (TRACK_X1 - TRACK_X0);
}

static void drawSlider() {
  drawBanded(0, SLIDER_Y, SCR_W, SLIDER_H, [&](Canvas &c) {
    const int cy = SLIDER_H / 2;
    uiCard(c, MARGIN, 0, SCR_W - 2 * MARGIN, SLIDER_H, CARD_R);
    uiText(c, 22, cy, "Jasność", C_LABEL);

    // Gałka = poziom bazowy, zapalone kropki = aktualna jasność (w trybie
    // auto różni się od bazy o korektę z fotorezystora), napis = aktualna
    // jasność
    auto levelX = [](int level) {
      return TRACK_X0 +
             (level - BRIGHT_MIN) * (TRACK_X1 - TRACK_X0) / (255 - BRIGHT_MIN);
    };
    const int fx = levelX(brightness), kx = levelX(baseLevel);
    for (int x = TRACK_X0; x <= TRACK_X1; x += 6)
      uiDot(c, x, cy, 2, x <= fx && brightness > 0 ? C_TEXT : C_OFF);
    uiDot(c, kx, cy, KNOB_R, C_ACCENT);
    uiDot(c, kx, cy, 2.5f, C_TEXT);

    char buf[8];
    snprintf(buf, sizeof(buf), "%d%%", (brightness * 100 + 127) / 255);
    uiDotText(c, AUTO_X - 14 - uiDotTextWidth(buf, 2), cy - 7, buf, 2, C_TEXT);

    const uint32_t ac = autoBright ? C_ACCENT : C_LABEL;
    uiOutline(c, AUTO_X, cy - AUTO_H / 2, AUTO_W, AUTO_H, AUTO_H / 2,
              autoBright ? C_ACCENT : C_DIM);
    uiText(c, AUTO_X + 14, cy, "AUTO", ac);
    uiDot(c, AUTO_X + AUTO_W - 16, cy, 3, autoBright ? C_ACCENT : C_OFF);
  });
}

// ---------------------------------------------------------------------------
// Ekran startowy z listą kroków

static constexpr int BOOT_CARD_X = 14, BOOT_CARD_Y = 104;
static constexpr int BOOT_CARD_W = SCR_W - 28, BOOT_CARD_H = 200;
static constexpr int BOOT_LINE_H = 30;
static constexpr int BOOT_MAX_LINES = 6;
static int bootLines = 0;
static char bootText[48]; // opis ostatniego wiersza

static void drawBootScreen() {
  drawBanded(0, 0, SCR_W, SCR_H, [](Canvas &c) {
    uiDotText(c, 18, 24, "STACJA POGODOWA", 4, C_TEXT);
    uiDot(c, 22, 76, 3.5f, C_ACCENT);
    uiText(c, 36, 76, "Uruchamianie - dotyk jeszcze nieaktywny", C_TEXT);
    uiCard(c, BOOT_CARD_X, BOOT_CARD_Y, BOOT_CARD_W, BOOT_CARD_H, CARD_R);
  });
  bootLines = 0;
}

// Rysuje na karcie count wierszy od first; draw(c) - ich zawartość
template <class F> static void drawBootRows(int first, int count, F &&draw) {
  const int inset = 10; // wnętrze karty, bez rogów i krawędzi
  const int top = inset + first * BOOT_LINE_H;
  drawBanded(BOOT_CARD_X + inset, BOOT_CARD_Y + top, BOOT_CARD_W - 2 * inset,
             count * BOOT_LINE_H, [&](Canvas &c) {
               uiCard(c, -inset, -top, BOOT_CARD_W, BOOT_CARD_H, CARD_R);
               draw(c);
             });
}

void displayBootStep(const char *text) {
  if (bootLines >= BOOT_MAX_LINES) { // brak miejsca - przewiń listę od nowa
    drawBootRows(0, BOOT_MAX_LINES, [](Canvas &) {});
    bootLines = 0;
  }
  bootLines++;
  strlcpy(bootText, text, sizeof(bootText));
  displayBootResult("...", BootState::Pending);
}

void displayBootResult(const char *result, BootState state) {
  if (bootLines == 0)
    return;
  drawBootRows(bootLines - 1, 1, [&](Canvas &c) {
    const int y = BOOT_LINE_H / 2, right = BOOT_CARD_W - 28;
    char num[4];
    snprintf(num, sizeof(num), "%02d", bootLines);
    uiText(c, 8, y, num, C_LABEL);
    // Długi opis (np. SSID) jest ucinany, żeby nie nachodził na wynik
    const int room = (right - uiTextWidth(result) - 32) / 8 - 1;
    uiText(c, 32, y, bootText, C_TEXT, Align::Left, room);
    const uint32_t color = state == BootState::Ok      ? C_TEXT
                           : state == BootState::Error ? C_ACCENT
                                                       : C_LABEL;
    uiText(c, right, y, result, color, Align::Right);
  });
}

// ---------------------------------------------------------------------------

void displayBegin(const uint8_t mac[6]) {
  memcpy(ownMac, mac, 6);
  // Dioda RGB płytki (aktywna stanem niskim) - wyłączona
  for (int pin : {PIN_LED_R, PIN_LED_G, PIN_LED_B}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }
  lcd.init();
  // T_IRQ (PENIRQ) w XPT2046 to wyjście open-drain, a moduł nie ma
  // podciągnięcia. LovyanGFX ustawia pin jako zwykłe wejście - bez pull-up pin
  // "pływa" i sterownik losowo pomija odczyty dotyku.
  if (PIN_TOUCH_IRQ >= 0) // -1 = T_IRQ niepodłączony
    pinMode(PIN_TOUCH_IRQ, INPUT_PULLUP);
  lcd.setRotation(1); // poziomo 480x320; obrócony obraz -> 3
  loadBrightness();
  lightBegin();
  lcd.setBrightness(brightness);

  bandBuf = (uint16_t *)heap_caps_malloc(BAND_PIXELS * sizeof(uint16_t),
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!bandBuf)
    Serial.println("[EKRAN] Brak pamieci na bufor ekranu");

  initTouch();
  drawBootScreen();
  fullRedraw = true;
}

void displayUpdate(const SensorData &d, bool dataChanged) {
  // Dotyk: przyciski na dolnym pasku przełączają ekrany (zegar zamyka
  // dotknięcie w dowolnym miejscu), a na ekranie
  // informacji przeciąganie po suwaku zmienia jasność, a przytrzymanie
  // przycisku kalibracji uruchamia kalibrację dotyku.
  // Krótkie przerwy w odczycie (XPT2046 gubi pojedyncze próbki przy
  // przesuwaniu palca) nie są traktowane jako puszczenie ekranu.
  // Przytrzymanie przycisku kalibracji toleruje dłuższe przerwy - odświeżanie
  // ekranu w tym czasie dodatkowo rozrzedza odczyty.
  const uint32_t RELEASE_MS = calPressed ? 300 : 80;
  static bool wasTouched = false;
  static bool dragging = false;
  static uint32_t lastTap = 0;
  static uint32_t calSince = 0;
  static uint32_t lastSeen = 0;
  int32_t tx = 0, ty = 0;
  bool touched = lcd.getTouch(&tx, &ty);
  if (touched)
    lastSeen = millis();
  else if (wasTouched && millis() - lastSeen < RELEASE_MS)
    touched = wasTouched = true,
    tx = -1; // nadal "wciśnięty", bez nowej pozycji
  if (touched && !wasTouched) {
    Serial.printf("[DOTYK] x=%ld y=%ld\n", (long)tx, (long)ty);
    int btn = navButtonAt(tx, ty);
    if (screen == Screen::Clock) { // dotknięcie w dowolnym miejscu zamyka zegar
      if (millis() - lastTap > 500) {
        lastTap = millis();
        screen = clockReturn;
        fullRedraw = true;
      }
    } else if (btn >= 0) {
      if (btn != (int)screen && millis() - lastTap > 250) {
        lastTap = millis();
        clockReturn = screen;
        screen = (Screen)btn;
        fullRedraw = true;
      }
    } else if (screen == Screen::Info && inSlider(ty)) {
      if (inAutoButton(tx)) {
        // Jasność płynnie przechodzi do bazy lub bazy z korektą
        autoBright = !autoBright;
        saveAutoBright();
        updateTarget();
        drawSlider();
      } else {
        dragging = true; // zmiana poziomu bazowego - tryb auto zostaje
      }
    } else if (screen == Screen::Info && inCalButton(tx, ty)) {
      calPressed = true;
      calSince = millis();
      drawInfo(d);
    }
  }
  if (calPressed) {
    if (!touched || (tx >= 0 && !inCalButton(tx, ty))) {
      calPressed = false; // puszczony za wcześnie lub palec zjechał
      Serial.printf("[DOTYK] Kalibracja: przerwane po %lu ms\n",
                    (unsigned long)(lastSeen - calSince));
      drawInfo(d);
    } else if (millis() - calSince >= CAL_HOLD_MS) {
      calPressed = false;
      recalibrateTouch();
      touched = false;
      fullRedraw = true;
    }
  }
  // Jasność z fotorezystora; suwak odświeżany najwyżej 5 razy na sekundę
  static uint32_t lastSliderDraw = 0;
  static bool sliderDirty = false;
  if (lightLoop())
    sliderDirty = true;
  if (sliderDirty && screen == Screen::Info && !fullRedraw &&
      millis() - lastSliderDraw >= 200) {
    sliderDirty = false;
    lastSliderDraw = millis();
    drawSlider();
  }

  if (touched && dragging && tx >= 0) {
    uint8_t level = sliderXToLevel(tx);
    if (level != baseLevel) {
      baseLevel = level;
      updateTarget();
      brightness = autoTarget; // od razu, bez płynnego przejścia
      lcd.setBrightness(brightness);
      drawSlider();
    }
  }
  if (!touched && dragging) {
    dragging = false;
    saveBase();
  }
  wasTouched = touched;

  static uint32_t lastColon = 0;
  if (screen == Screen::Clock && !fullRedraw &&
      millis() - lastColon >= COLON_FRAME_MS) {
    lastColon = millis();
    drawColon();
  }

  static uint32_t lastTick = 0;
  static bool lastStale = true;
  bool tick = millis() - lastTick >= 1000;
  bool stale = isStale(d);
  if (!fullRedraw && !dataChanged && !tick && stale == lastStale)
    return;
  lastTick = millis();

  if (fullRedraw && screen != Screen::Clock) { // zegar rysuje cały ekran
    drawBackground();
    drawNav();
  }

  switch (screen) {
  case Screen::Main:
    drawHeader("STACJA POGODOWA", d);
    if (fullRedraw || dataChanged || stale != lastStale)
      drawMainTiles(d);
    drawFooter(d);
    break;
  case Screen::Temp:
  case Screen::Hum:
  case Screen::Press: {
    const MetricInfo &m = METRICS[(int)screen - (int)Screen::Temp];
    drawHeader(m.title, d);
    // Nowy odczyt lub przesunięcie osi czasu o pełną godzinę
    if (fullRedraw || dataChanged || chartEndFor(timeNow()) != chartEnd)
      drawChart(m);
    break;
  }
  case Screen::Clock:
    if (fullRedraw || dataChanged || stale != lastStale ||
        clockMinute() != clockShown)
      drawClock(d);
    break;
  default:
    drawHeader("INFORMACJE", d);
    if (fullRedraw || dataChanged)
      updateBatteryTrend();
    drawInfo(d);
    if (fullRedraw)
      drawSlider();
    break;
  }
  lastStale = stale;
  fullRedraw = false;
}
