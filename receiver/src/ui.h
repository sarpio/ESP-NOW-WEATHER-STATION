#pragma once

// Prymitywy graficzne interfejsu "dot matrix": ciemne karty na ciepłym
// gradiencie, tekst i wykresy z kropek, jeden kolor akcentu.
// Rysują z antyaliasingiem wprost do bufora RGB565 (bez LovyanGFX) i zawsze
// przycinają do granic bufora, więc działają przy rysowaniu pasami.

#include <stddef.h>
#include <stdint.h>

// Kolory 0xRRGGBB
static constexpr uint32_t C_TEXT = 0xF4F1EC;   // wartości, świecące kropki
static constexpr uint32_t C_LABEL = 0xA39D97;  // opisy
static constexpr uint32_t C_DIM = 0x6E6965;    // dane nieaktualne, linie osi
static constexpr uint32_t C_OFF = 0x393634;    // zgaszone kropki, siatka
static constexpr uint32_t C_ACCENT = 0xFF4B1F; // akcent i ostrzeżenia
static constexpr uint32_t C_BLACK = 0x000000;

// Wycinek (pas) obszaru rysowania. Współrzędne funkcji rysujących są
// współrzędnymi obszaru; w buforze są wiersze y0..y1-1.
struct Canvas {
  uint16_t *buf; // RGB565 z zamienionymi bajtami (format magistrali ekranu)
  int w;
  int y0, y1;
  int sx, sy; // położenie obszaru na ekranie (ciągłość tła i ditheringu)

  void set(int x, int y, uint32_t color);
  void blend(int x, int y, uint32_t color, int alpha); // alpha 0..255
};

void uiFill(Canvas &c, uint32_t color);

// Tło ekranu: poświata z lewego górnego rogu przechodząca w grafit
void uiBackground(Canvas &c);

// Karta z zaokrąglonymi rogami i delikatną krawędzią
void uiCard(Canvas &c, int x, int y, int w, int h, int r, bool active = false);

// Obrys zaokrąglonego prostokąta (np. "pigułka")
void uiOutline(Canvas &c, int x, int y, int w, int h, int r, uint32_t color);

// Kropka i pierścień; środek i promień mogą być ułamkowe
void uiDot(Canvas &c, float cx, float cy, float r, uint32_t color);
void uiRing(Canvas &c, float cx, float cy, float r, float thick,
            uint32_t color);

// Tekst matrycowy 5x7 z kropek co pitch px (wysokość 7 * pitch).
// (x, y) = lewy górny róg; akcenty wielkich liter wystają o 2 * pitch w górę.
// Małe polskie litery są rysowane jak wielkie. Zwraca x za tekstem.
int uiDotText(Canvas &c, int x, int y, const char *s, int pitch,
              uint32_t color);
int uiDotTextWidth(const char *s, int pitch);

// Mały tekst o stałej szerokości (8 px na znak); y = środek wiersza.
// Teksty w obu fontach są w UTF-8 (ASCII i polskie litery).
enum class Align { Left, Center, Right };
void uiText(Canvas &c, int x, int y, const char *s, uint32_t color,
            Align align = Align::Left, int maxChars = 1000);
int uiTextWidth(const char *s);

// Znak stopnia w obu fontach
#define UI_DEG "\x7F"

// Linia z kropek rozmieszczonych w stałych odstępach wzdłuż łamanej
class DotPath {
public:
  DotPath(Canvas &c, float step, float r) : c(c), step(step), r(r) {}
  void moveTo(float x, float y, uint32_t color);
  void lineTo(float x, float y, uint32_t color);

private:
  Canvas &c;
  float step, r;
  float px = 0, py = 0;
  float left = 0; // odległość do następnej kropki
};
