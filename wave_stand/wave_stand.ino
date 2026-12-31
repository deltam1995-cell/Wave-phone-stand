// Stalak "Wave" - postotak baterije na Waveshare ESP32-C6-LCD-1.47
// Mobitel salje:  http://<IP pločice>/battery?p=75&c=1
//   p = postotak (0-100), c = 1 na punjaču, 0 skinut
// Potrebno: esp32 by Espressif (3.x) i biblioteka "GFX Library for Arduino"
// Tools > Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)"
// Datoteka assets.h mora biti u istoj mapi.

#include <WiFi.h>
#include <WebServer.h>
#include <Arduino_GFX_Library.h>
#include <time.h>
#include <math.h>
#include "assets.h"

// ---- UPIŠI SVOJE ----
const char *WIFI_SSID = "IME_MREZE";
const char *WIFI_PASS = "LOZINKA";
// ---------------------

const int PIN_BL = 22;
const uint8_t BRIGHTNESS = 120;   // danju, 0-255
const uint8_t NIGHT_BRIGHTNESS = 3;   // nocu; povecaj ako se nista ne vidi
const int NIGHT_FROM = 20, NIGHT_TO = 5;   // sati
const uint32_t SPI_SPEED = 80000000; // ako slika treperi ili je crna, stavi 40000000
const uint8_t ROTATION = 1;       // ako je slika naopako, stavi 3

Arduino_DataBus *bus = new Arduino_ESP32SPI(15 /*DC*/, 14 /*CS*/, 7 /*SCK*/, 6 /*MOSI*/);
Arduino_GFX *gfx = new Arduino_ST7789(bus, 21 /*RST*/, ROTATION, true /*IPS*/,
                                      172, 320, 34, 0, 34, 0);
WebServer server(80);


int percent = -1;                 // -1 = još nema podatka
bool charging = false;
unsigned long lastUpdate = 0;
bool wasOnline = false;

String clockText() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return "";
  char buf[6];
  strftime(buf, sizeof(buf), "%H:%M", &t);
  return String(buf);
}

// cijeli zaslon se crta u memoriji pa se salje odjednom (bez treperenja)
Arduino_Canvas *cv = new Arduino_Canvas(320, 172, gfx);
uint16_t *fb = nullptr;
const int W = 320, H = 172;
const uint32_t FRAME_MS = 33;                 // oko 30 slika u sekundi
const uint32_t IDLE_LOOP = 10UL * 60 * 30;    // prica se ponavlja svakih 10 minuta
uint32_t tick = 0, idleStart = 0;
bool wasIdle = false;
unsigned long lastFrame = 0;

uint16_t rgb(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

static inline void blend(int x, int y, uint16_t c, int a) {   // a = 0..255
  if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
  uint16_t &d = fb[y * W + x];
  if (a >= 250) { d = c; return; }
  int r = d >> 11, g = (d >> 5) & 63, b = d & 31;
  r += (((c >> 11) - r) * a) >> 8;
  g += ((((c >> 5) & 63) - g) * a) >> 8;
  b += (((c & 31) - b) * a) >> 8;
  d = (r << 11) | (g << 5) | b;
}

// ESP32-C6 sporo racuna s decimalama, zato se po pikselu racuna samo s cijelim brojevima
void disc(float cx, float cy, float r, uint16_t c, int a = 255) {   // meki rub
  int X = (int)(cx * 16), Y = (int)(cy * 16), R = (int)(r * 16);
  int in = R > 8 ? (R - 8) * (R - 8) : 0, out = (R + 8) * (R + 8);
  for (int y = (Y - R - 16) >> 4; y <= (Y + R + 16) >> 4; y++) {
    int dy = y * 16 - Y, dy2 = dy * dy;
    for (int x = (X - R - 16) >> 4; x <= (X + R + 16) >> 4; x++) {
      int dx = x * 16 - X, d2 = dx * dx + dy2;
      if (d2 >= out) continue;
      blend(x, y, c, d2 <= in ? a : a * (out - d2) / (out - in));
    }
  }
}

void glow(float cx, float cy, float r, uint16_t c, int a) {   // svjetlosni oblak
  int X = (int)cx, Y = (int)cy, R = (int)r;
  if (R < 1 || a <= 0) return;
  int r2 = R * R, inv = 65536 / r2;
  for (int y = max(Y - R, 0); y <= min(Y + R, H - 1); y++) {
    int dy2 = (y - Y) * (y - Y);
    for (int x = max(X - R, 0); x <= min(X + R, W - 1); x++) {
      int d2 = (x - X) * (x - X) + dy2;
      if (d2 >= r2) continue;
      int k = ((r2 - d2) * inv) >> 8;                        // 0..256
      blend(x, y, c, (a * ((k * k) >> 8)) >> 8);
    }
  }
}

int16_t SINQ[256];                              // tablica sinusa, puni se u setup()

// glatki prsten (elipsa)
void ring(float cx, float cy, float rx, float ry, uint16_t c, int a) {
  int X = (int)(cx * 256), Y = (int)(cy * 256), RX = (int)rx, RY = (int)(ry * 4);
  int step = rx > 60 ? 1 : 2;
  for (int i = 0; i < 512; i += step) {
    int x = X + (RX * SINQ[((i >> 1) + 64) & 255]), y = Y + ((RY * SINQ[(i >> 1) & 255]) >> 2);
    int ix = x >> 8, iy = y >> 8, fx = x & 255, fy = y & 255;
    blend(ix, iy, c, (a * (256 - fx) * (256 - fy)) >> 16);  blend(ix + 1, iy, c, (a * fx * (256 - fy)) >> 16);
    blend(ix, iy + 1, c, (a * (256 - fx) * fy) >> 16);
    blend(ix + 1, iy + 1, c, (a * fx * fy) >> 16);
  }
}

int textWidth(const Font &f, const String &s) {
  int w = 0;
  for (unsigned i = 0; i < s.length(); i++)
    if (s[i] >= f.first && s[i] <= f.last) w += f.g[s[i] - f.first].adv;
  return w;
}

// y = donja linija slova; vraca x iza teksta
int text(const Font &f, const String &s, int x, int y, uint16_t color, int alpha = 255) {
  for (unsigned i = 0; i < s.length(); i++) {
    if (s[i] < f.first || s[i] > f.last) continue;
    const Glyph &g = f.g[s[i] - f.first];
    for (int j = 0; j < g.h; j++)
      for (int k = 0; k < g.w; k++)
        blend(x + g.xo + k, y + g.yo + j, color, f.a[g.off + j * g.w + k] * alpha / 255);
    x += g.adv;
  }
  return x;
}

// tekst s mekom sjenom, da se cita na svakoj pozadini
int label(const Font &f, const String &s, int x, int y, uint16_t color) {
  text(f, s, x + 1, y + 1, 0, 140);
  return text(f, s, x, y, color);
}

// slicica s prozirnoscu; (cx, floorY) = sredina i pod, flip = gleda ulijevo
// fy moze imati decimale: tada se dva retka mijesaju pa je lebdenje potpuno glatko
void sprite(const Sprite &s, int cx, float floorY, bool flip = false, int alpha = 255) {
  int fy = (int)floorf(floorY), frac = (int)((floorY - fy) * 255);
  static uint16_t prevC[140];
  static uint8_t prevA[140];
  memset(prevA, 0, sizeof(prevA));
  int i = 0, total = s.w * s.h, left = 0, skip = 0;
  uint32_t n = 0;
  for (; i < total + s.w; i++) {
    while (!skip && !left && n < s.len) { skip = s.data[n++]; left = s.data[n++]; }
    uint16_t c = 0;
    int a = 0;
    if (skip) skip--;
    else if (left && i < total) {
      c = s.data[n] | (s.data[n + 1] << 8);
      a = s.data[n + 2] * alpha / 255;
      n += 3;
      left--;
    }
    int col = i % s.w, row = i / s.w;
    int x = flip ? cx - s.dx - col - 1 : cx + s.dx + col, y = fy + s.dy + row;
    if (!frac) blend(x, y, c, a);
    else {
      int now = a * (255 - frac), before = prevA[col] * frac, sum = now + before;
      if (sum > 255) blend(x, y, now >= before ? c : prevC[col], sum / 255);
      prevC[col] = c;
      prevA[col] = a;
    }
  }
}

void clockAt(uint16_t color) {
  String t = clockText();
  if (t.length()) label(CLOCK, t, W - 10 - textWidth(CLOCK, t), 20, color);
}

// ================= PUNJENJE: robot gura energiju =================
void drawCharging(bool full) {
  const uint16_t CYAN = rgb(130, 245, 255), WHITE = 0xFFFF;
  float p = (tick % 60) / 60.0f;
  int edge = percent * W / 100;
  int shift = (tick * 2) % W;                       // energija tece
  for (int y = 0; y < H; y++) {
    float ef = full ? W : constrain(edge + 3.5f * sinf(y / 15.0f + 6.2832f * p) + 1.5f * sinf(y / 6.0f - 12.566f * p), 0.0f, (float)W);
    int e = (int)ef;
    uint16_t *row = fb + y * W;
    const uint16_t *lit = BG_FULL + y * W, *dark = BG_EMPTY + y * W;
    for (int x = 0; x < e; x++) row[x] = lit[(x - shift + W) % W];
    for (int x = e; x < W; x++) row[x] = dark[x];
    if (!full && e < W) {
      blend(e, y, lit[(e - shift + W) % W], (int)((ef - e) * 255));
      for (int x = e - 9; x <= e + 9; x++) {        // sjaj na rubu
        float d = fabsf(x + 0.5f - ef);
        if (d < 1.4f) blend(x, y, WHITE, (int)(230 - d * 90));
        else if (d < 9) blend(x, y, CYAN, (int)((9 - d) * (9 - d) * 2));
      }
    }
  }
  // mjehurici energije
  for (int i = 0; i < 16; i++) {
    float u = fmodf(tick * (0.004f + (i % 4) * 0.0015f) + i * 0.137f, 1.0f);
    float x = u * max(edge - 6, 0), y = 12 + (i * 47) % 148 + 4 * sinf(u * 12 + i);
    if (edge > 14) disc(x, y, 0.8f + (i % 3) * 0.6f, WHITE, (int)(190 * sinf(3.1416f * u)));
  }

  bool textLeft = edge >= 192;
  String num = String(percent);
  int width = textWidth(BIG, num) + 4 + textWidth(MID, "%");
  String state = full ? "FULL" : "CHARGING";
  int ex = max(edge, 84);                           // ruke robota su na rubu
  int rx = ex - 41;

  glow(rx, 165, 34, 0, 150);                        // sjena
  if (full) {
    int j = tick % 24;
    float lift = 14 * fabsf(sinf(3.1416f * j / 24));
    sprite(CHEER[j > 3 && j < 21], 252, 165 - lift);
    for (int i = 0; i < 14; i++) {                  // konfeti
      const uint16_t cols[3] = { rgb(255, 215, 90), rgb(255, 110, 180), CYAN };
      int y = (tick * (1 + i % 3) + i * 41) % H;
      disc(150 + (i * 37) % 165 + 4 * sinf(tick * 0.1f + i), y, 1.6f, cols[i % 3]);
    }
  } else {
    // tragovi brzine
    for (int i = 0; i < 4; i++) {
      int u = (tick * 3 + i * 17) % 60;
      for (int k = 0; k < 14; k++) blend(rx - 26 - u + k, 104 + i * 15, WHITE, (60 - u) * k / 4);
    }
    sprite(PUSH[tick % 24], rx, 165);
    // elektricni luk i iskre kod ruku
    for (int s = 0; s < 3; s++) {
      float x = ex - 2, y = 130 + s * 3;
      uint32_t r = (tick / 2) * 2654435761u + s * 97531u;
      for (int k = 0; k < 6; k++) {
        r = r * 1103515245u + 12345u;
        float nx = x + 1.5f + (r >> 28) % 4, ny = y + (int)((r >> 16) % 13) - 6 + (s - 1) * 2;
        for (int q = 0; q < 4; q++) disc(x + (nx - x) * q / 4, y + (ny - y) * q / 4, 0.7f, s == 1 ? WHITE : CYAN, 230 - k * 30);
        x = nx; y = ny;
      }
    }
    glow(ex, 133, 16 + 3 * sinf(tick * 0.5f), CYAN, 150);
    for (int i = 0; i < 9; i++) {
      float u = fmodf(tick * 0.05f + i * 0.111f, 1.0f), a = i * 2.4f;
      disc(ex + 34 * u * fabsf(cosf(a)), 133 + 30 * u * sinf(a) + 14 * u * u, 1.3f * (1 - u) + 0.4f, WHITE, (int)(255 * (1 - u)));
    }
  }

  int x = 14;
  if (!textLeft) x = min(max(edge + 14, 170), W - 6 - max(width, textWidth(SMALL, state)));
  int base = textLeft ? 68 : 84;
  int after = label(BIG, num, x, base, WHITE);
  label(MID, "%", after + 4, base, rgb(190, 245, 255));
  disc(x + 8, base + 17, 3.0f, CYAN, 120 + (int)(130 * fabsf(sinf(tick * 0.1f))));
  label(SMALL, state, x + 17, base + 22, rgb(225, 240, 255));
  clockAt(rgb(215, 225, 255));
}

// ================= BEZ PUNJENJA: trazi, sutne, pa meditira =================
void drawCell(float x, float y, bool upright) {   // prazna baterija
  int w = upright ? 17 : 32, h = upright ? 32 : 17;
  int x0 = (int)x - w / 2, y0 = (int)y - h;
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) {
      bool corner = (i == 0 || i == w - 1) && (j == 0 || j == h - 1);
      bool shell = i < 3 || i >= w - 3 || j < 3 || j >= h - 3;
      if (!corner) blend(x0 + i, y0 + j, shell ? rgb(235, 240, 255) : rgb(30, 24, 66), 255);
    }
  if (upright) { for (int i = 0; i < 8; i++) for (int j = 1; j <= 3; j++) blend(x0 + 4 + i, y0 - j, rgb(200, 205, 235), 255); }
  else { for (int i = 0; i < 3; i++) for (int j = 0; j < 8; j++) blend(x0 + w + i, y0 + 5 + j, rgb(200, 205, 235), 255); }
  if ((tick / 9) % 2)
    for (int i = 0; i < (upright ? 9 : 5); i++)
      for (int j = 0; j < (upright ? 4 : 9); j++) blend(x0 + 4 + i, y0 + (upright ? h - 8 : 4) + j, rgb(255, 80, 100), 255);
}

void orbit(float cx, float cy, bool front) {      // kugle koje kruze oko robota
  for (int i = 0; i < 3; i++) {
    float a = tick * 0.025f + i * 2.0944f;
    if ((sinf(a) > 0) != front) continue;
    const uint16_t cols[3] = { rgb(120, 240, 255), rgb(255, 150, 210), rgb(255, 220, 130) };
    for (int k = 7; k >= 0; k--) {
      float b = a - k * 0.07f, x = cx + 68 * cosf(b), y = cy + 17 * sinf(b) - 10 * cosf(b);
      if (k) disc(x, y, 2.6f - k * 0.28f, cols[i], 110 - k * 13);
      else { glow(x, y, 9, cols[i], 190); disc(x, y, 2.8f, 0xFFFF); }
    }
  }
}

void drawZen(uint32_t t) {                        // t = slike od pocetka meditacije
  float rise = min(t / 90.0f, 1.0f);
  rise = rise * rise * (3 - 2 * rise);
  float floorY = 165 - rise * (15 + 4 * sinf(tick * 0.05f));
  float cy = floorY - 52;
  int breath = (int)((tick % 180) * 12 / 180);    // jedan udah = 6 sekundi

  glow(160, cy - 8, 66 + 6 * sinf(tick * 0.035f), rgb(150, 230, 255), (int)(100 * rise));
  for (int i = 0; i < 3; i++) {                   // valovi mira na vodi
    float u = fmodf(tick / 120.0f + i / 3.0f, 1.0f);
    ring(160, 163, 26 + 80 * u, 2.5f + 7 * u, rgb(190, 235, 255), (int)(200 * (1 - u) * rise));
  }
  glow(160, 165, 40 - 6 * rise, 0, (int)(190 - 70 * rise));
  orbit(160, cy, false);
  sprite(ZEN[breath], 160, floorY);
  orbit(160, cy, true);
  for (int i = 0; i < 14; i++) {                  // krijesnice
    float u = fmodf(tick * (0.0016f + (i % 4) * 0.0006f) + i * 0.0713f, 1.0f);
    float x = 20 + (i * 67) % 280 + 9 * sinf(u * 9 + i), y = 166 - u * 130;
    int a = (int)(220 * sinf(3.1416f * u));
    glow(x, y, 4.5f, rgb(255, 230, 150), a / 2);
    disc(x, y, 0.9f, rgb(255, 250, 220), a);
  }
}

// oblacic s mislima: prvo utikac (nema struje), pa upitnik, pa ideja
void thought(int k) {
  const uint16_t WHITE = rgb(245, 247, 255), INK = rgb(50, 44, 110), GOLD = rgb(255, 196, 40);
  if (k > 6) disc(222, 76, 3, WHITE);
  if (k > 12) disc(231, 68, 5, WHITE);
  if (k <= 18) return;
  disc(252, 50, 17, WHITE); disc(270, 44, 21, WHITE); disc(289, 51, 16, WHITE); disc(268, 57, 18, WHITE);
  if (k < 56) {                                   // prekrizen utikac
    for (int j = 0; j < 12; j++) for (int i = 0; i < 16; i++) blend(262 + i, 46 + j, INK, 255);
    disc(270, 57, 6, INK);
    for (int j = 0; j < 8; j++) for (int i = 0; i < 3; i++) { blend(265 + i, 38 + j, INK, 255); blend(272 + i, 38 + j, INK, 255); }
    for (int i = -16; i <= 16; i++) disc(270 + i, 50 + i * 0.8f, 1.8f, rgb(255, 70, 90));
  } else if (k < 88) {
    text(MID, "?", 263, 61, INK);
  } else {                                        // ideja!
    glow(270, 47, 20, GOLD, 180);
    disc(270, 45, 9, GOLD);
    for (int j = 0; j < 7; j++) for (int i = 0; i < 9; i++) blend(266 + i, 53 + j, j % 3 == 2 ? WHITE : INK, 255);
    for (int i = 0; i < 5; i++) {
      float a = 3.14159f + i * 0.7854f;
      for (int r = 13; r < 18; r++) disc(270 + r * cosf(a), 45 + r * sinf(a), 0.8f, GOLD);
    }
  }
}

void drawIdle(bool online, bool waiting) {
  uint32_t t = (tick - idleStart) % IDLE_LOOP;
  memcpy(fb, BG_NIGHT, W * H * 2);
  for (int i = 0; i < 12; i++) {                  // treptanje zvijezda
    float k = sinf(tick * 0.06f + i * 2.1f);
    if (k > 0) glow((i * 89 + 31) % W, (i * 37 + 9) % 80, 4, 0xFFFF, (int)(200 * k));
  }

  if (t >= 480) {
    drawZen(t - 480);
  } else if (t < 150) {                           // trazi sa svjetiljkom
    int x = -40 + (int)t * 23 / 15;
    for (int i = 0; i < 80; i++) {                // snop
      int half = 3 + i / 3;
      for (int y = -half; y <= half; y++) blend(x + 46 + i, 136 + y + i / 5, rgb(255, 240, 170), (105 - i) * (half - abs(y) + 2) / (half + 2));
    }
    drawCell(236, 165, false);
    glow(x, 165, 30, 0, 140);
    sprite(TORCH[t % 12], x, 165);
    if ((t / 30) % 2) label(MID, "?", x - 6, 66 - (t / 4) % 3, rgb(255, 215, 100));
  } else if (t < 174) {                           // nasao je!
    drawCell(236, 165, false);
    glow(190, 165, 30, 0, 140);
    sprite(CHEER[0], 190, 165);
    label(MID, "!", 224, 62, rgb(255, 215, 100));
  } else if (t < 264) {                           // razocaran: ne puni se
    drawCell(236, 165, false);
    glow(190, 165, 30, 0, 140);
    sprite(SAD[(t / 20) % 2], 190, 165);
    int a = (t - 174) % 36;                       // suza
    if (a < 30) { disc(212, 90 + a * a / 14.0f, 2.6f, rgb(130, 230, 255), 240 - a * 6); disc(212, 87 + a * a / 14.0f, 1.3f, rgb(130, 230, 255), 240 - a * 6); }
    label(SMALL, "...", 222, 66, rgb(200, 205, 240));
  } else if (t < 384) {                           // razmislja sto ce
    int k = t - 264;
    drawCell(236, 165, false);
    glow(190, 165, 30, 0, 140);
    sprite(THINK[(t / 24) % 2], 190, 165);
    thought(k);
  } else if (t < 420) {                           // odlucio: sut!
    int k = t < 390 ? 0 : t < 396 ? 1 : 2;
    if (t < 396) drawCell(236, 165, false);
    else { float u = (t - 396) / 30.0f; drawCell(236 + u * 120, 165 - 200 * u + 120 * u * u, (t / 3) % 2); }
    glow(192, 165, 30, 0, 140);
    sprite(KICK[k], 192, 165);
    if (t >= 396 && t < 408)
      for (int i = 0; i < 8; i++) {
        float r = 4 + (t - 396) * 2;
        disc(230 + r * cosf(i * 0.785f), 154 + r * sinf(i * 0.785f), 2, rgb(255, 215, 100), 255 - (t - 396) * 18);
      }
  } else {                                        // ide na meditaciju
    float u = (t - 420) / 60.0f;
    if (t < 426) { float v = (t - 396) / 30.0f; drawCell(236 + v * 120, 165 - 200 * v + 120 * v * v, (t / 3) % 2); }
    int x = 192 - (int)(32 * u);
    glow(x, 165, 30, 0, 140);
    sprite(WALK[t % 12], x, 165, true);
  }

  const uint16_t SOFT = rgb(230, 232, 255);
  if (!online) label(SMALL, "SEARCHING WI-FI", 10, 20, SOFT);
  else if (waiting) {
    label(SMALL, "WAITING FOR PHONE", 10, 20, SOFT);
    label(SMALL, WiFi.localIP().toString(), 10, 37, rgb(140, 240, 255));
  } else label(SMALL, "NOT CHARGING", 10, 20, SOFT);
  clockAt(SOFT);
}

void draw() {
  bool online = WiFi.status() == WL_CONNECTED;
  bool waiting = percent < 0;
  bool full = online && !waiting && percent >= 100 && charging;
  bool busy = online && !waiting && charging;
  if (!busy && !wasIdle) idleStart = tick;        // prica krece od pocetka
  wasIdle = !busy;
  if (busy) drawCharging(full);
  else drawIdle(online, waiting);
  cv->flush();
}

// nocu prigusi osvjetljenje (vrijeme dolazi s interneta)
void updateBrightness() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return;
  bool night = t.tm_hour >= NIGHT_FROM || t.tm_hour < NIGHT_TO;
  analogWrite(PIN_BL, night ? NIGHT_BRIGHTNESS : BRIGHTNESS);
}

void handleBattery() {
  String p = server.arg("p");
  bool valid = p.length() > 0 && p.length() <= 3;
  for (unsigned i = 0; i < p.length(); i++)
    if (!isDigit(p[i])) valid = false;

  if (!valid || p.toInt() > 100) {
    server.send(400, "text/plain", "p mora biti 0-100");
    return;
  }
  percent = p.toInt();
  charging = server.arg("c") != "0";
  lastUpdate = millis();
  draw();
  server.send(200, "text/plain", "OK");
}

void setup() {
  for (int i = 0; i < 256; i++) SINQ[i] = (int16_t)lroundf(256 * sinf(6.2831853f * i / 256));
  gfx->begin(SPI_SPEED);
  cv->begin(GFX_SKIP_OUTPUT_BEGIN);
  fb = cv->getFramebuffer();
  analogWrite(PIN_BL, BRIGHTNESS);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  draw();

  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org");
  server.on("/battery", handleBattery);
  server.begin();
}

void loop() {
  server.handleClient();
  updateBrightness();

  bool online = WiFi.status() == WL_CONNECTED;
  if (online != wasOnline) {
    wasOnline = online;
    draw();
  }

  // 3 sata bez javljanja: stari postotak više nije pouzdan
  if (percent >= 0 && millis() - lastUpdate > 3UL * 60 * 60 * 1000) {
    percent = -1;
    draw();
  }

  // animacija
  uint32_t now = millis() / FRAME_MS;            // brzina ne ovisi o tome koliko slika stigne
  if (now != lastFrame) {
    lastFrame = now;
    tick = now;
    draw();
  }
  delay(1);
}
