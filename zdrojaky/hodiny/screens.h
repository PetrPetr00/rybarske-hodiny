// Kresleni obrazovek. Ciste C++ bez knihoven, aby slo stejny kod vykreslit i na PC (nahled).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "fonts.h"
#include "version.h"

static const int W = 384, H = 168;            // jak to vidi clovek (na sirku)
static const int FB = 168 / 8 * 384;          // nativne 168x384
static const int16_t NOVAL = -32768;

enum Screen : uint8_t { SC_MAIN, SC_WATER, SC_INFO, SC_PORTAL, SC_MSG, SC_EMPTY };

// Vse, co je videt. Pamatuje se pres spanek, aby slo predchozi obraz znovu vykreslit.
struct View {
  uint8_t screen, hh, mm, wday, day, mon, timeOk, hasNet;
  uint16_t year, mv;
  int16_t water, wmin, wmax, box;             // desetiny stupne
  int8_t pct;
  int16_t pct10;                              // desetiny procenta, jen na obrazovce Stav
  uint8_t estDay, estMon;
  int16_t estDays;                            // -1 = zatim nevim
  int16_t corr;                               // odchylka hodin v setinach s, NOVAL = nezname
  uint8_t syD, syM, syH, syMi;                // posledni serizeni, syD=0 -> nikdy
  uint8_t night;                              // nocni uspora, kresli se po 5 minutach
  uint8_t live;                               // prave se meri voda
  uint8_t ip[4];                              // posledni pripojeni, 0 = zatim nebylo
  int8_t rssi;
  char text[34];                              // ssid / heslo / zprava
};

struct Canvas {
  uint8_t *b;                                 // 1 = bila
  void clear() { memset(b, 0xFF, FB); }
  void px(int x, int y, bool black = true) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    int nx = 167 - y, ny = x;
    uint8_t m = 0x80 >> (nx & 7);
    uint8_t &c = b[ny * 21 + nx / 8];
    if (black) c &= ~m; else c |= m;
  }
  void rect(int x, int y, int w, int h, bool black = true) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) px(i, j, black);
  }
  void frame(int x, int y, int w, int h, int t) {
    rect(x, y, w, t); rect(x, y + h - t, w, t); rect(x, y, t, h); rect(x + w - t, y, t, h);
  }
  static uint16_t utf(const char *&s) {
    uint8_t c = *s++;
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && *s) return ((c & 31) << 6) | (*s++ & 63);
    if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { uint16_t r = ((c & 15) << 12) | ((s[0] & 63) << 6) | (s[1] & 63); s += 2; return r; }
    return '?';
  }
  static const Glyph *find(const Font &f, uint16_t cp) {
    for (int i = 0; i < f.n; i++) if (f.g[i].cp == cp) return &f.g[i];
    return nullptr;
  }
  static int width(const Font &f, const char *s) {
    int w = 0;
    while (*s) { auto g = find(f, utf(s)); if (g) w += g->adv; }
    return w;
  }
  // y = ucari; align 0 vlevo, 1 stred, 2 vpravo
  void text(const Font &f, int x, int y, const char *s, int align = 0, bool black = true) {
    if (align) x -= align == 1 ? width(f, s) / 2 : width(f, s);
    while (*s) {
      auto g = find(f, utf(s));
      if (!g) continue;
      int bw = (g->w + 7) / 8;
      for (int j = 0; j < g->h; j++) for (int i = 0; i < g->w; i++)
        if (f.b[g->off + j * bw + i / 8] & (0x80 >> (i & 7))) px(x + g->x + i, y + g->y + j, black);
      x += g->adv;
    }
  }
};

static void fmtT(char *o, size_t n, int16_t v, const char *unit) {
  if (v == NOVAL) { snprintf(o, n, "--%s", unit); return; }
  int a = v < 0 ? -v : v;
  snprintf(o, n, "%s%d,%d%s", v < 0 ? "-" : "", a / 10, a % 10, unit);
}

// mesicek = nocni uspora
static void moon(Canvas &c, int x, int y) {
  for (int j = -8; j <= 8; j++) for (int i = -8; i <= 8; i++)
    if (i * i + j * j <= 66 && (i - 5) * (i - 5) + (j + 3) * (j + 3) > 50) c.px(x + i, y + j);
}

static void battery(Canvas &c, const View &v) {
  char s[24];
  if (v.mv > 4300) { c.text(F_S, W - 8, 21, "USB", 2); return; }
  bool low = v.pct <= 15;
  snprintf(s, sizeof s, low ? "NABÍT! %d %%" : "%d %%", v.pct);
  int tw = Canvas::width(F_S, s), x = W - 46 - tw;
  if (low) c.rect(x - 6, 3, tw + 12, 24);
  c.text(F_S, x, 21, s, 0, !low);
  c.frame(W - 36, 8, 26, 14, 2); c.rect(W - 10, 12, 3, 6);
  c.rect(W - 33, 11, 20 * v.pct / 100, 8);
}

static void render(const View &v, uint8_t *buf) {
  static const char *DN[] = {"neděle", "pondělí", "úterý", "středa", "čtvrtek", "pátek", "sobota"};
  Canvas c{buf};
  c.clear();
  char s[64], t[16];
  char hm[8] = "--:--";
  if (v.timeOk) snprintf(hm, sizeof hm, "%d:%02d", v.hh, v.mm);

  if (v.screen == SC_EMPTY) {
    c.text(F_M, W / 2, 72, "Baterie je vybitá", 1);
    c.text(F_S, W / 2, 104, "Připoj nabíječku (USB-C)", 1);
    return;
  }
  if (v.screen == SC_PORTAL) {
    c.rect(0, 0, W, 30); c.text(F_S, W / 2, 21, "Nastavení Wi-Fi", 1, false);
    c.text(F_S, 10, 56, "1. V mobilu se připoj na Wi-Fi:");
    c.text(F_S, 28, 78, "Rybarske-hodiny");
    snprintf(s, sizeof s, "heslo: %s", v.text); c.text(F_S, 28, 100, s);
    c.text(F_S, 10, 126, "2. Otevři v prohlížeči: 192.168.4.1");
    c.text(F_S, 10, 154, "Konec: stiskni tlačítko");
    return;
  }
  if (v.screen == SC_MSG) {
    c.text(F_S, W / 2, 90, v.text, 1);
    return;
  }

  // horni lista
  if (v.screen == SC_MAIN) {
    if (v.timeOk) snprintf(s, sizeof s, "%s %d. %d. %d", DN[v.wday % 7], v.day, v.mon, v.year);
    else snprintf(s, sizeof s, "čas není nastavený");
  } else snprintf(s, sizeof s, v.screen == SC_WATER ? (v.live ? "Voda: měřím" : "Voda") : "Stav hodin");
  c.text(F_S, 8, 21, s);
  if (v.screen != SC_MAIN) c.text(F_S, 190, 21, hm, 1);
  battery(c, v);
  if (v.night && v.pct > 15) moon(c, 254, 15);
  c.rect(0, 29, W, 2);

  if (v.screen == SC_MAIN) {
    c.text(F_XL, W / 2, 129, hm, 1);
    c.rect(0, 137, W, 2);
    if (!v.timeOk) {
      c.text(F_S, W / 2, 159, "Podrž tlačítko 5 s = nastavení Wi-Fi", 1);
      return;
    }
    fmtT(t, sizeof t, v.water, " °C");
    c.text(F_S, 8, 160, "voda"); c.text(F_M, 58, 162, t);
    fmtT(t, sizeof t, v.box, " °C");
    int w = Canvas::width(F_M, t);
    c.text(F_M, W - 8, 162, t, 2); c.text(F_S, W - 16 - w, 160, "krabička", 2);
  } else if (v.screen == SC_WATER) {
    fmtT(t, sizeof t, v.water, " °C");
    c.text(F_L, W / 2, 104, t, 1);
    if (v.water == NOVAL) c.text(F_S, W / 2, 152, "čidlo není připojené", 1);
    else {
      char a[12], b[12];
      fmtT(a, sizeof a, v.wmin, "°"); fmtT(b, sizeof b, v.wmax, "°");
      snprintf(s, sizeof s, "dnes min %s   max %s", a, b);
      c.text(F_S, W / 2, 152, s, 1);
    }
  } else {
    snprintf(s, sizeof s, "Baterie: %d,%d %%  (%d,%03d V)", v.pct10 / 10, v.pct10 % 10, v.mv / 1000, v.mv % 1000);
    c.text(F_S, 8, 52, s);
    if (v.estDays >= 0) snprintf(s, sizeof s, "Vydrží asi %d dní, do %d. %d.", v.estDays, v.estDay, v.estMon);
    else snprintf(s, sizeof s, "Výdrž: zatím se učí (pár dní)");
    c.text(F_S, 8, 73, s);
    if (v.syD && v.corr != NOVAL) {
      int a = v.corr < 0 ? -v.corr : v.corr;
      snprintf(s, sizeof s, "Seřízeno: %d. %d. v %d:%02d (%s%d,%02d s)", v.syD, v.syM, v.syH, v.syMi, v.corr < 0 ? "-" : "+", a / 100, a % 100);
    } else if (v.syD) snprintf(s, sizeof s, "Seřízeno: %d. %d. v %d:%02d", v.syD, v.syM, v.syH, v.syMi);
    else snprintf(s, sizeof s, "Seřízeno: ještě ne");
    c.text(F_S, 8, 94, s);
    snprintf(s, sizeof s, "Wi-Fi: %s", v.hasNet ? v.text : "není uložená");
    c.text(F_S, 8, 115, s);
    if (v.ip[0]) {
      snprintf(s, sizeof s, "%d.%d.%d.%d, signál %s (%d)", v.ip[0], v.ip[1], v.ip[2], v.ip[3],
               v.rssi >= -65 ? "dobrý" : v.rssi >= -78 ? "střední" : "slabý", v.rssi);
      c.text(F_S, 8, 136, s);
    }
    c.text(F_S, 8, 159, "Podrž 5 s = Wi-Fi"); c.text(F_S, W - 8, 159, "v" FW_VER, 2);
  }
}
