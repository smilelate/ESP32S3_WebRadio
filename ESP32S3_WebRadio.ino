/*
 * ============================================================================
 *  ESP32-S3 网络收音机（Arduino IDE 单文件版）
 * ----------------------------------------------------------------------------
 *  硬件：ESP32-S3 N16R8 + MAX98357A + 3W 4Ω 喇叭
 *        2.25" ST7789 (284x76) main screen
 *        旋转编码器 x2（音量 / 选台）
 *
 *  依赖库（库管理器里搜名字装）：
 *    - ESP32-audioI2S   (schreibfaul1，搜 "ESP32-audioI2S")
 *    - LovyanGFX       (中文台名用它自带的 efontCN 字体，不用 U8g2)
 *
 *  板型设置（Arduino IDE → 工具）：
 *    Board        : ESP32S3 Dev Module
 *    PSRAM        : OPI PSRAM          ← 必须，否则缓冲不够会卡
 *    Flash Size   : 16MB
 *    Partition    : 16M Flash (3MB APP/9.9MB FATFS) 或 Huge APP
 *
 *  界面文字全部英文。台名用 LovyanGFX 自带 efontCN 字体渲染，不需要 U8g2 库。
 * ============================================================================
 */

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <time.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "Audio.h"

/* ============================ 1. 用户配置 ============================ */

/* ---- WiFi：可填多组，开机按顺序尝试，连上即停 ---- */
struct WifiAp { const char* ssid; const char* pass; };

static const WifiAp WIFI_LIST[] = {
  { "Judian0107",  "12345678" },
  // { "YON123",  "12345678" },
  // { "IQZ8","12345678" },
};
static const int WIFI_N = (int)(sizeof(WIFI_LIST) / sizeof(WIFI_LIST[0]));

#define USE_TFT      1        // 2.25" main screen

/* ---- I2S 功放 MAX98357A ---- */
#define PIN_BCLK   4
#define PIN_LRC    5
#define PIN_DIN    6

/* ---- 2.25" TFT ST7789 ---- */
#define TFT_SCLK   12
#define TFT_MOSI   11
#define TFT_CS     10
#define TFT_DC     13
#define TFT_RST    -1   /* -1 = 不用 GPIO 复位；屏幕 RES 直接接板子 RST(EN) 脚 */
#define TFT_BL     15
/* 背光亮度 0-255；黄底偏刺眼，默认 204（约 80%） */
#define TFT_BL_LEVEL 204
/* 2.25" 76x284 长条屏：驱动芯片内部是 240x320 的显存，
   实际画面只占其中一个窗口，必须给出偏移量，否则就是满屏噪点。
   偏移 82/18 是这块 76x284 屏的标准值。 */
#define TFT_NATIVE_W 76
#define TFT_NATIVE_H 284
#define TFT_OFFX     82
#define TFT_OFFY     18
#define TFT_ROT      1        // 1 或 3；如果画面上下颠倒就改成 3
#define TFT_W        284      // 旋转后的横屏尺寸
#define TFT_H        76

/* ---- 2.25" TFT SPI ---- */

/* ---- 编码器 ---- */
#define ENC1_A   1            // 音量
#define ENC1_B   2
#define ENC1_SW  16
#define ENC2_A   38           // 选台
#define ENC2_B   47
#define ENC2_SW  17           // GPIO48 接板载 RGB 灯，改到空闲的 GPIO17

/* ============================ 2. 全局对象 ============================ */

/* 配色：深空蓝 HUD 风（按 284x76 设计稿取的 RGB565） */
static const uint16_t CLR_BG    = 0xFEA0;   // #FFD400 黄底
static const uint16_t CLR_PANEL = 0xFEA0;   // 黄底顶栏
static const uint16_t CLR_FG    = 0x0000;   // 黑字
static const uint16_t CLR_DIM   = 0x52AA;   // #555555 深灰
static const uint16_t CLR_LBL   = 0x39C7;   // #3A3A3A 更深
static const uint16_t CLR_LINE  = 0xCD40;   // #C8A800 分隔线
static const uint16_t CLR_ACC   = 0x1B9D;   // #1A73E8 蓝
static const uint16_t CLR_GREEN = 0x0BC5;   // #0A7A2E 绿
static const uint16_t CLR_CYAN  = 0x0BF4;   // #0B7FA6 青
static const uint16_t CLR_GLOW  = 0x2B5F;   // #2E6BFF 蓝
static const uint16_t CLR_WARN  = 0xB291;   // #B45309 橙
static const uint16_t CLR_DIM2  = 0x7BCF;   // #7A7A7A 浅灰
static const uint16_t CLR_HAIR  = 0xCD04;   // #C9A227 细分隔线
static const uint16_t CLR_BARBG = 0xEE00;   // #E8C000 音量条底槽

/* ---- TFT 驱动 ---- */
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789 _panel;
  lgfx::Bus_SPI      _bus;
  lgfx::Light_PWM    _light;
public:
  LGFX() {
    {
      auto c = _bus.config();
      c.spi_host    = SPI2_HOST;
      c.spi_mode    = 0;
      c.freq_write  = 40000000;
      c.freq_read   = 16000000;
      c.spi_3wire   = false;
      c.use_lock    = true;
      c.dma_channel = SPI_DMA_CH_AUTO;
      c.pin_sclk    = TFT_SCLK;
      c.pin_mosi    = TFT_MOSI;
      c.pin_miso    = -1;
      c.pin_dc      = TFT_DC;
      _bus.config(c);
      _panel.setBus(&_bus);
    }
    {
      auto c = _panel.config();
      c.pin_cs          = TFT_CS;
      c.pin_rst         = TFT_RST;
      c.pin_busy        = -1;
      c.panel_width     = TFT_NATIVE_W;
      c.panel_height    = TFT_NATIVE_H;
      c.offset_x        = TFT_OFFX;
      c.offset_y        = TFT_OFFY;
      c.offset_rotation = 0;
      c.readable        = false;
      c.invert          = false;   /* 白底黑字：面板本身会反相，这里必须关掉 */
      c.rgb_order       = false;
      c.dlen_16bit      = false;
      c.bus_shared      = false;
      _panel.config(c);
    }
    {
      auto c = _light.config();
      c.pin_bl      = TFT_BL;
      c.invert      = false;
      c.freq        = 12000;
      c.pwm_channel = 7;
      _light.config(c);
      _panel.setLight(&_light);
    }
    setPanel(&_panel);
  }
};

LGFX tft;
lgfx::LGFX_Sprite spr(&tft);
lgfx::LovyanGFX*  gfx = &tft;
bool g_useSprite = false;

Audio audio;
Preferences prefs;

/* ============================ 3. 电台数据 ============================ */

extern const char STATION_DATA[];      // 定义在文件末尾

struct Station {
  const char* name;
  const char* group;
  const char* url;
};

static Station* g_st = nullptr;
static int      g_n  = 0;

/* STATION_DATA 是只读常量，复制一份到可写内存（优先 PSRAM），
 * 再把分隔符就地改成 '\0'，这样每个字段都是合法的 C 字符串。
 * 否则 url 会一路串到下一个台名，connecttohost 必然失败。 */
static char* g_buf = nullptr;

/* 自定义电台：每行 "名称\t分组\tURL"，存放在 LittleFS 的 userdata 分区 */
static String g_userSta;
#define USER_STA_PATH   "/stations.csv"
#define MAX_USER        1000
#define MAX_USER_BYTES  120000

/* ---------- 我的收藏：按 URL 记录，存放 LittleFS ---------- */
#define FAV_PATH  "/fav.txt"
static String g_fav;                       /* "\nurl1\nurl2"，首部 \n 便于整词匹配 */
static int    g_favIdx[1024];              /* 收藏台在 g_st 中的下标 */
static int    g_favN = 0;
static bool   g_listFav = false;           /* 当前列表是否为收藏列表 */

static bool isFav(const char* url) {
  if (!url || !*url || g_fav.length() == 0) return false;
  String k = "\n";
  k += url;
  return g_fav.indexOf(k) >= 0;
}
static int favCount() {
  int c = 0;
  for (int i = 0; i < (int)g_fav.length(); ++i)
    if (g_fav[i] == '\n') ++c;
  return c;
}
static void addFav(const char* url) {
  if (!url || !*url || isFav(url)) return;
  g_fav += "\n";
  g_fav += url;
}
static void delFav(const char* url) {
  if (!url || !*url) return;
  String k = "\n";
  k += url;
  int p = g_fav.indexOf(k);
  if (p >= 0) g_fav.remove(p, k.length());
}
static void loadFav() {
  g_fav = "";
  File f = LittleFS.open(FAV_PATH, "r");
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length()) addFav(line.c_str());
  }
  f.close();
}
static void saveFav() {
  File f = LittleFS.open(FAV_PATH, "w");
  if (!f) return;
  if (g_fav.length() > 1) f.print(g_fav.substring(1));  /* 去掉首个 \n */
  f.close();
}
static void buildFavList() {
  g_favN = 0;
  for (int i = 0; i < g_n && g_favN < 1024; ++i)
    if (isFav(g_st[i].url)) g_favIdx[g_favN++] = i;
}

/* 常驻 Web 服务：正常播放时提供电台管理页，配网时提供配网页 */
static WebServer g_srv(80);
static DNSServer g_dns;
static bool      g_portalMode = false;

static void parseStations() {
  size_t blen = strlen(STATION_DATA);
  size_t ulen = g_userSta.length();
  size_t len  = blen + (ulen ? ulen + 1 : 0);

  if (g_buf) { free(g_buf); g_buf = nullptr; }
  if (g_st)  { free(g_st);  g_st  = nullptr; }

  g_buf = (char*)ps_malloc(len + 1);
  if (!g_buf) g_buf = (char*)malloc(len + 1);
  if (!g_buf) { g_n = 0; return; }

  size_t off = 0;
  if (ulen) {                        /* 自定义台置顶，排在所有内置台之前 */
    memcpy(g_buf, g_userSta.c_str(), ulen);
    off = ulen;
    g_buf[off++] = '\n';
  }
  memcpy(g_buf + off, STATION_DATA, blen + 1);

  /* 第一遍：按行断开，统计数量 */
  int n = 0;
  for (size_t p = 0; p < len; ) {
    size_t e = p;
    while (e < len && g_buf[e] != '\n') ++e;
    if (e > p) ++n;
    if (e < len) g_buf[e] = '\0';
    p = e + 1;
  }

  g_st = (Station*)malloc(sizeof(Station) * (n ? n : 1));
  if (!g_st) { g_n = 0; return; }

  /* 第二遍：切分 台名 \t 分组 \t 地址 */
  int i = 0;
  size_t p = 0;
  while (p < len && i < n) {
    char* s = g_buf + p;
    size_t l = strlen(s);
    if (l && s[l - 1] == '\r') s[--l] = '\0';
    if (l) {
      char* t1 = strchr(s, '\t');
      if (t1) {
        *t1 = '\0';
        char* t2 = strchr(t1 + 1, '\t');
        if (t2) {
          *t2 = '\0';
          g_st[i].name  = s;
          g_st[i].group = t1 + 1;
          g_st[i].url   = t2 + 1;
          ++i;
        }
      }
    }
    p += l + 1;
  }
  g_n = i;
}

/* ============================ 4. 运行状态 ============================ */

enum { ST_IDLE, ST_CONNECT, ST_PLAY, ST_PAUSE, ST_FAIL };

static int      g_cur      = 0;
static int      g_vol      = 12;         // 0..21
static int      g_state    = ST_IDLE;
#define MODE_NORMAL 0
#define MODE_SELECT 1
#define MODE_HOME   2
static int      g_mode     = MODE_HOME;   // 2=主页 0=播放卡片 1=选台列表
static int      g_sel      = 0;           // 列表高亮的台
static int      g_homeSel  = 0;           // 主页高亮的分组
static uint32_t g_lastDet  = 0;           // 上一次旋钮跳变时刻（加速用）
static uint32_t g_playAt   = 0;
static uint32_t g_uiAt     = 0;


static const char* stateEn() {
  switch (g_state) {
    case ST_CONNECT: return "连接";
    case ST_PLAY:    return "播放";
    case ST_PAUSE:   return "暂停";
    case ST_FAIL:    return "失败";
    default:         return "空闲";
  }
}

/* ============================ 5. 编码器 / 按键 ============================ */

struct Enc {
  uint8_t pa, pb;
  int8_t  last;
  int8_t  delta;

  void begin() {
    pinMode(pa, INPUT_PULLUP);
    pinMode(pb, INPUT_PULLUP);
    last  = (digitalRead(pa) << 1) | digitalRead(pb);
    delta = 0;
  }
  void poll() {
    static const int8_t T[16] = { 0, -1, 1, 0, 1, 0, 0, -1,
                                 -1, 0, 0, 1, 0, 1, -1, 0 };
    int8_t cur = (digitalRead(pa) << 1) | digitalRead(pb);
    if (cur != last) {
      delta += T[(last << 2) | cur];
      last = cur;
    }
  }
  int8_t take() { int8_t d = delta / 4; delta -= d * 4; return d; }
};

struct Btn {
  uint8_t  pin;
  bool     last;
  uint32_t tDown;
  bool     longFired;
  bool     evShort;
  bool     evLong;

  void begin() {
    pinMode(pin, INPUT_PULLUP);
    last = digitalRead(pin);
    tDown = 0; longFired = false; evShort = false; evLong = false;
  }
  void poll() {
    bool now = digitalRead(pin);
    if (last && !now) { tDown = millis(); longFired = false; }
    if (!last && now && !longFired && millis() - tDown > 30) evShort = true;
    if (!now && !longFired && millis() - tDown > 900) {
      longFired = true;
      evLong = true;
    }
    last = now;
  }
  bool shortPress() { bool v = evShort; evShort = false; return v; }
  bool longPress()  { bool v = evLong;  evLong  = false; return v; }
};

static Enc encVol = { ENC1_A, ENC1_B, 0, 0 };
static Enc encCh  = { ENC2_A, ENC2_B, 0, 0 };
static Btn btnVol = { ENC1_SW, false, 0, false, false, false };
static Btn btnCh  = { ENC2_SW, false, 0, false, false, false };

/* ============================ 6. 显示 ============================ */

/* UTF-8 字符字节数（截断时不能把一个汉字劈开） */
static int utf8Bytes(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c >> 5) == 0x6) return 2;
  if ((c >> 4) == 0xE) return 3;
  return 4;
}

/* ---- 字体：10 / 12 / 16 三档；tw=true 用繁体字库，bold=true 用粗体 ---- */
static const lgfx::IFont* fontOf(int px, bool tw, bool bold = false) {
  if (tw) {
    if (px <= 10) return (const lgfx::IFont*)&lgfx::fonts::efontTW_10;
    if (px >= 16) return bold ? (const lgfx::IFont*)&lgfx::fonts::efontTW_16_b
                              : (const lgfx::IFont*)&lgfx::fonts::efontTW_16;
    return (const lgfx::IFont*)&lgfx::fonts::efontTW_12;
  }
  if (px <= 10) return (const lgfx::IFont*)&lgfx::fonts::efontCN_10;
  if (px >= 16) return bold ? (const lgfx::IFont*)&lgfx::fonts::efontCN_16_b
                            : (const lgfx::IFont*)&lgfx::fonts::efontCN_16;
  return (const lgfx::IFont*)&lgfx::fonts::efontCN_12;
}

/* 港澳台组的台名是繁体，必须用繁体字库 */
static bool tradGroup(const char* grp) {
  return strcmp(grp, "港澳台频道") == 0;
}

/* 自定义电台条数（定义在网页管理部分，这里提前声明） */
static int userCount();

/* 主页的分组标签：固定 3 个，有自定义台时追加第 4 个。
 * 字号只取 10 / 16 两档，16 ÷ 10 = 1.6 ≈ φ；上下区按 76 ÷ 1.618 ≈ 47 分割。 */
#define HOME_SPLIT_Y 47
static const char* HOME_BASE[3]  = { "国际频道", "国内频道", "港澳台频道" };
static const char* HOME_SHORT[3] = { "国际", "国内", "港澳台" };

static int homeTabCount() {
  int n = 4;                       /* 国际 / 国内 / 港澳台 / 收藏 */
  if (userCount() > 0) n++;
  return n;
}
static const char* homeTabName(int i) {
  if (i < 3) return HOME_BASE[i];
  if (i == 3) return "收藏";
  return "自定义";
}
static const char* homeTabShort(int i) {
  if (i < 3) return HOME_SHORT[i];
  if (i == 3) return "收藏";
  return "自定义";
}
/* 某个分组里的电台数量 */
static int groupCount(const char* grp) {
  int c = 0;
  for (int i = 0; i < g_n; ++i) {
    if (strcmp(g_st[i].group, grp) == 0) c++;
  }
  return c;
}

/* 用字库自身的度量精确测宽，避免估算造成裁切/重叠 */
static int wTxt(lgfx::LovyanGFX* g, const char* s, int px, bool tw,
                bool bold = false) {
  g->setFont(fontOf(px, tw, bold));
  return (int)g->textWidth(s);
}

/* 左上角对齐画字 */
static void txt(lgfx::LovyanGFX* g, int x, int y, const char* s, int px,
                uint16_t fg, uint16_t bg = CLR_BG, bool tw = false,
                bool bold = false) {
  g->setTextDatum(lgfx::top_left);
  g->setTextWrap(false);
  g->setTextColor(fg, bg);
  g->setFont(fontOf(px, tw, bold));
  g->drawString(s, x, y);
}

/* 自动降字号 + 超长截断，保证文字不越界 */
static void drawFit(lgfx::LovyanGFX* g, int x, int y, const char* s,
                    int maxW, int px, uint16_t fg, uint16_t bg = CLR_BG,
                    bool tw = false) {
  if (wTxt(g, s, px, tw) <= maxW) { txt(g, x, y, s, px, fg, bg, tw); return; }
  if (px > 12 && wTxt(g, s, 12, tw) <= maxW) { txt(g, x, y, s, 12, fg, bg, tw); return; }
  if (px > 10 && wTxt(g, s, 10, tw) <= maxW) { txt(g, x, y, s, 10, fg, bg, tw); return; }

  char buf[120];
  int n = 0;
  int dotW = wTxt(g, "..", 10, tw);
  for (const char* p = s; *p; ) {
    int l = utf8Bytes((unsigned char)*p);
    if (n + l + 4 >= (int)sizeof(buf)) break;
    memcpy(buf + n, p, l);
    n += l;
    buf[n] = 0;
    if (wTxt(g, buf, 10, tw) + dotW > maxW) { n -= l; buf[n] = 0; break; }
    p += l;
  }
  strcat(buf, "..");
  txt(g, x, y, buf, 10, fg, bg, tw);
}

#if USE_TFT

static void tftText(lgfx::LovyanGFX* g, int x, int y, const char* s,
                    bool big, uint16_t color) {
  txt(g, x, y, s, big ? 16 : 12, color, CLR_BG);
}

/* ---------------- 时间 ---------------- */

static void fmtDate(char* out, size_t n) {
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (now < 1600000000) { snprintf(out, n, "--/--"); return; }
  snprintf(out, n, "%02d-%02d", tmv.tm_mon + 1, tmv.tm_mday);
}

static const char* fmtWeek() {
  static const char* W[] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (now < 1600000000) return "--";
  return W[tmv.tm_wday];
}

static void fmtClock(char* out, size_t n) {
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (now < 1600000000) { snprintf(out, n, "--:--"); return; }
  snprintf(out, n, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
}

/* ---------------- 农历 / 二十四节气 ---------------- */

/* 1900-2099 每年：bit4..bit15 十二个月月长（1=30 天），bit16 闰月月长，低 4 位闰月号 */
static const uint32_t LUNAR_INFO[200] = {
  0x04BD8, 0x04AE0, 0x0A570, 0x054D5, 0x0D260, 0x0D950, 0x16554, 0x056A0, 0x09AD0, 0x055D2,  /* 1900 */
  0x04AE0, 0x0A5B6, 0x0A4D0, 0x0D250, 0x1D255, 0x0B540, 0x0D6A0, 0x0ADA2, 0x095B0, 0x14977,  /* 1910 */
  0x04970, 0x0A4B0, 0x0B4B5, 0x06A50, 0x06D40, 0x1AB54, 0x02B60, 0x09570, 0x052F2, 0x04970,  /* 1920 */
  0x06566, 0x0D4A0, 0x0EA50, 0x16A95, 0x05AD0, 0x02B60, 0x186E3, 0x092E0, 0x1C8D7, 0x0C950,  /* 1930 */
  0x0D4A0, 0x1D8A6, 0x0B550, 0x056A0, 0x1A5B4, 0x025D0, 0x092D0, 0x0D2B2, 0x0A950, 0x0B557,  /* 1940 */
  0x06CA0, 0x0B550, 0x15355, 0x04DA0, 0x0A5B0, 0x14573, 0x052B0, 0x0A9A8, 0x0E950, 0x06AA0,  /* 1950 */
  0x0AEA6, 0x0AB50, 0x04B60, 0x0AAE4, 0x0A570, 0x05260, 0x0F263, 0x0D950, 0x05B57, 0x056A0,  /* 1960 */
  0x096D0, 0x04DD5, 0x04AD0, 0x0A4D0, 0x0D4D4, 0x0D250, 0x0D558, 0x0B540, 0x0B6A0, 0x195A6,  /* 1970 */
  0x095B0, 0x049B0, 0x0A974, 0x0A4B0, 0x0B27A, 0x06A50, 0x06D40, 0x0AF46, 0x0AB60, 0x09570,  /* 1980 */
  0x04AF5, 0x04970, 0x064B0, 0x074A3, 0x0EA50, 0x06B58, 0x05AC0, 0x0AB60, 0x096D5, 0x092E0,  /* 1990 */
  0x0C960, 0x0D954, 0x0D4A0, 0x0DA50, 0x07552, 0x056A0, 0x0ABB7, 0x025D0, 0x092D0, 0x0CAB5,  /* 2000 */
  0x0A950, 0x0B4A0, 0x0BAA4, 0x0AD50, 0x055D9, 0x04BA0, 0x0A5B0, 0x15176, 0x052B0, 0x0A930,  /* 2010 */
  0x07954, 0x06AA0, 0x0AD50, 0x05B52, 0x04B60, 0x0A6E6, 0x0A4E0, 0x0D260, 0x0EA65, 0x0D530,  /* 2020 */
  0x05AA0, 0x076A3, 0x096D0, 0x04AFB, 0x04AD0, 0x0A4D0, 0x1D0B6, 0x0D250, 0x0D520, 0x0DD45,  /* 2030 */
  0x0B5A0, 0x056D0, 0x055B2, 0x049B0, 0x0A577, 0x0A4B0, 0x0AA50, 0x1B255, 0x06D20, 0x0ADA0,  /* 2040 */
  0x14B63, 0x09370, 0x049F8, 0x04970, 0x064B0, 0x168A6, 0x0EA50, 0x06AA0, 0x1A6C4, 0x0AAE0,  /* 2050 */
  0x092E0, 0x0D2E3, 0x0C960, 0x0D557, 0x0D4A0, 0x0DA50, 0x05D55, 0x056A0, 0x0A6D0, 0x055D4,  /* 2060 */
  0x052D0, 0x0A9B8, 0x0A950, 0x0B4A0, 0x0B6A6, 0x0AD50, 0x055A0, 0x0ABA4, 0x0A5B0, 0x052B0,  /* 2070 */
  0x0B273, 0x06930, 0x07337, 0x06AA0, 0x0AD50, 0x14B55, 0x04B60, 0x0A570, 0x054E4, 0x0D160,  /* 2080 */
  0x0E968, 0x0D520, 0x0DAA0, 0x16AA6, 0x056D0, 0x04AE0, 0x0A9D4, 0x0A2D0, 0x0D150, 0x0F252,  /* 2090 */
};

static const char* LUNAR_MON[12] = {
  "正月", "二月", "三月", "四月", "五月", "六月",
  "七月", "八月", "九月", "十月", "冬月", "腊月"
};
static const char* LUNAR_DAY[30] = {
  "初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
  "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十",
  "廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十"
};

static int lunarLeapMonth(int y) { return LUNAR_INFO[y - 1900] & 0x0F; }
static int lunarMonthDays(int y, int m) {
  return (LUNAR_INFO[y - 1900] & (0x10000u >> m)) ? 30 : 29;
}
static int lunarLeapDays(int y) {
  if (!lunarLeapMonth(y)) return 0;
  return (((LUNAR_INFO[y - 1900] >> 4) >> 12) & 1) ? 30 : 29;
}
static int lunarYearDays(int y) {
  int s = 348;
  uint32_t b = LUNAR_INFO[y - 1900] >> 4;
  for (int i = 0; i < 12; ++i) s += (b >> i) & 1;
  return s + lunarLeapDays(y);
}

static bool isLeapYear(int y) {
  return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static void solarToLunar(int sy, int sm, int sd,
                         int* ly, int* lm, int* ld, bool* lLeap) {
  static const uint8_t MD[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  long days = 0;
  for (int y = 1900; y < sy; ++y) days += isLeapYear(y) ? 366 : 365;
  for (int m = 1; m < sm; ++m) days += MD[m - 1] + ((m == 2 && isLeapYear(sy)) ? 1 : 0);
  days += sd - 1 - 30;                   /* 1900-01-31 = 农历 1900 年正月初一 */

  int y = 1900;
  while (y < 2099 && days >= lunarYearDays(y)) { days -= lunarYearDays(y); ++y; }

  int leapM = lunarLeapMonth(y);
  int m = 1;
  bool l = false;
  while (m <= 12) {
    int dm = l ? lunarLeapDays(y) : lunarMonthDays(y, m);
    if (days < dm) break;
    days -= dm;
    if (l) { l = false; ++m; }
    else if (m == leapM) { l = true; }
    else { ++m; }
  }
  *ly = y; *lm = m; *ld = (int)days + 1; *lLeap = l;
}

/* 21 世纪 24 节气 C 值（寿星通用公式，已用天文算法校验 2020-2045） */
static const float TERM_C[24] = {
  5.4055f, 20.12f,  3.87f,  18.73f,  5.63f,  20.646f,   /* 1-3 月 */
  4.81f,   20.1f,   5.52f,  21.04f,  5.678f, 21.37f,    /* 4-6 月 */
  7.108f,  22.83f,  7.5f,   23.13f,  7.646f, 23.042f,   /* 7-9 月 */
  8.318f,  23.438f, 7.438f, 22.36f,  7.18f,  21.94f     /* 10-12 月 */
};
static const char* TERM_NAME[24] = {
  "小寒", "大寒", "立春", "雨水", "惊蛰", "春分",
  "清明", "谷雨", "立夏", "小满", "芒种", "夏至",
  "小暑", "大暑", "立秋", "处暑", "白露", "秋分",
  "寒露", "霜降", "立冬", "小雪", "大雪", "冬至"
};

/* 通用公式的已知例外（与天文实测差 1 天） */
static int termFix(int y, int idx) {
  if (y == 2020 && idx == 22) return -1;
  if (y == 2021 && idx == 23) return -1;
  if (y == 2026 && idx == 3)  return -1;
  if (y == 2037 && idx == 17) return -1;
  if (y == 2040 && idx == 18) return -1;
  if (y == 2042 && idx == 13) return -1;
  return 0;
}

static int termDay(int y, int idx) {
  int yy = y % 100;
  int d = (int)(yy * 0.2422f + TERM_C[idx]) - (yy / 4);
  if (isLeapYear(y) && idx < 4) d += 1;
  return d + termFix(y, idx);
}

/* 今天如果是节气日，返回节气名，否则返回空串 */
static const char* solarTermToday() {
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (now < 1600000000) return "";

  int y = tmv.tm_year + 1900, m = tmv.tm_mon + 1, d = tmv.tm_mday;
  int i0 = (m - 1) * 2;
  for (int k = 0; k < 2; ++k) {
    if (termDay(y, i0 + k) == d) return TERM_NAME[i0 + k];
  }
  return "";
}

/* 生成 "农历冬月初三" / "农历闰四月初十" */
static void fmtLunar(char* out, size_t n) {
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (now < 1600000000) { snprintf(out, n, "农历--"); return; }

  int ly, lm, ld;
  bool lp;
  solarToLunar(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
               &ly, &lm, &ld, &lp);
  snprintf(out, n, "农历%s%s%s", lp ? "闰" : "",
           LUNAR_MON[lm - 1], LUNAR_DAY[ld - 1]);
}

/* ---------------- 主界面 ---------------- */

static void renderTFT() {
  lgfx::LovyanGFX* g = gfx;
  char buf[64], date[12], clk[12], idx[16], db[8];

  g->startWrite();
  g->fillScreen(CLR_BG);

  /* ---------- 主页：日期/星期/时间/信号/开发者 + 分组入口 ---------- */
  if (g_mode == MODE_HOME) {
    bool online = (WiFi.status() == WL_CONNECTED);
    int rssi = online ? WiFi.RSSI() : -99;
    snprintf(db, sizeof(db), "%ddB", rssi);
    fmtClock(clk, sizeof(clk));
    fmtDate(date, sizeof(date));

    /* 顶层左：时间 14px（字库落到 12px 档） */
    txt(g, 5, 2, clk, 14, CLR_FG, CLR_BG, false, true);

    /* 顶层右：信号格 + dB + 开发者（从右往左排） */
    int devW = wTxt(g, "开发者：杨东风", 10, false);
    int dbW  = wTxt(g, db, 10, false);
    int devX = TFT_W - 4 - devW;
    int dbX  = devX - 5 - dbW;
    int icX  = dbX - 4 - 11;

    txt(g, devX, 4, "开发者：杨东风", 10, CLR_DIM2);
    txt(g, dbX, 4, db, 10, CLR_DIM);

    int bars = !online ? 0 : (rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -80 ? 2 : 1);
    for (int i = 0; i < 4; ++i) {
      int h = 3 + i * 2;
      g->fillRect(icX + i * 3, 14 - h, 2, h, (i < bars) ? CLR_FG : CLR_HAIR);
    }

    /* 第二行：左=阳历+星期，右=节气；无节气时农历靠右，两端铺满 */
    char lunar[32];
    fmtLunar(lunar, sizeof(lunar));
    const char* term = solarTermToday();

    snprintf(buf, sizeof(buf), "%s %s", date, fmtWeek());
    txt(g, 4, 24, buf, 10, CLR_DIM);

    int lw = wTxt(g, lunar, 10, false);
    if (term[0]) {
      txt(g, (TFT_W - lw) / 2, 24, lunar, 10, CLR_DIM);
      txt(g, TFT_W - 4 - wTxt(g, term, 10, false), 24, term, 10, CLR_FG);
    } else {
      txt(g, TFT_W - 4 - lw, 24, lunar, 10, CLR_DIM);
    }

    g->drawFastHLine(0, HOME_SPLIT_Y, TFT_W, CLR_HAIR);

    int nTab = homeTabCount();
    int segW = TFT_W / nTab;
    if (g_homeSel >= nTab) g_homeSel = 0;

    for (int i = 0; i < nTab; ++i) {
      const char* nm = homeTabName(i);
      bool tw = tradGroup(nm);
      bool hi = (i == g_homeSel);
      int  sx = i * segW;
      char lbl[24];
      int cnt = (i == 3) ? favCount() : groupCount(nm);
      snprintf(lbl, sizeof(lbl), "%s %d", homeTabShort(i), cnt);

      if (hi) g->fillRect(sx + 2, HOME_SPLIT_Y + 3, segW - 4, 22, CLR_FG);
      int ww = wTxt(g, lbl, 10, tw);
      txt(g, sx + (segW - ww) / 2, HOME_SPLIT_Y + 10, lbl, 10,
          hi ? CLR_BG : CLR_FG, hi ? CLR_FG : CLR_BG, tw);
      if (i) g->drawFastVLine(sx, HOME_SPLIT_Y + 5, 15, CLR_HAIR);
    }

    g->endWrite();
    if (g_useSprite) spr.pushSprite(0, 0);
    return;
  }

  if (!g_n) {
    g->endWrite();
    if (g_useSprite) spr.pushSprite(0, 0);
    return;
  }

  /* ---------- 选台列表 ---------- */
  if (g_mode == MODE_SELECT) {
    int ln = g_listFav ? g_favN : g_n;
    int sel = ln ? (((g_sel % ln) + ln) % ln) : 0;

    g->drawFastHLine(0, 15, TFT_W, CLR_HAIR);

    if (ln <= 0) {
      drawFit(g, 4, 2, "收藏夹是空的", TFT_W - 8, 12, CLR_FG, CLR_BG);
      drawFit(g, 8, 30, "按备用键给电台打星", TFT_W - 16, 10, CLR_DIM, CLR_BG);
    } else {
      int sid = g_listFav ? g_favIdx[sel] : sel;
      snprintf(buf, sizeof(buf), "%s %d/%d  %s",
               g_listFav ? "收藏" : "选择", sel + 1, ln, g_st[sid].group);
      drawFit(g, 4, 2, buf, TFT_W - 8, 12, CLR_FG, CLR_BG);

      for (int i = 0; i < 3; ++i) {
        int k = sel + i - 1;
        while (k < 0)   k += ln;
        while (k >= ln) k -= ln;
        int id = g_listFav ? g_favIdx[k] : k;
        int  y  = 25 + i * 18;
        bool hi = (i == 1);
        if (hi) g->fillRect(2, y - 3, TFT_W - 4, 17, CLR_FG);

        char nb[96];
        snprintf(nb, sizeof(nb), "%s%s",
                 isFav(g_st[id].url) ? "★ " : "", g_st[id].name);
        drawFit(g, 8, y, nb, TFT_W - 16, 12,
                hi ? CLR_BG : (id == g_cur ? CLR_FG : CLR_DIM),
                hi ? CLR_FG : CLR_BG, tradGroup(g_st[id].group));
      }
    }
    g->endWrite();
    if (g_useSprite) spr.pushSprite(0, 0);
    return;
  }

  const Station& st = g_st[g_cur];
  bool tw = tradGroup(st.group);

  /* ---------- 顶部左：分组；顶部右：信号 dB + 时间 ---------- */
  txt(g, 6, 3, st.group, 10, CLR_DIM);

  int rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -99;
  snprintf(db, sizeof(db), "%ddB", rssi);
  fmtClock(clk, sizeof(clk));
  int xClk = TFT_W - 4 - wTxt(g, clk, 12, false);
  int xDb  = xClk - 6 - wTxt(g, db, 10, false);
  txt(g, xDb, 3, db, 10, CLR_DIM);
  txt(g, xClk, 1, clk, 12, CLR_FG);

  fmtDate(date, sizeof(date));
  snprintf(buf, sizeof(buf), "%s %s", date, fmtWeek());
  txt(g, 6, 15, buf, 10, CLR_DIM2);

  /* ---------- 台名：居中、最大；超长自动降号并截断 ---------- */
  int npx = 16;
  if (wTxt(g, st.name, 16, tw, true) > TFT_W - 24) npx = 12;
  if (npx == 12 && wTxt(g, st.name, 12, tw) > TFT_W - 12) {
    drawFit(g, 6, 27, st.name, TFT_W - 12, 12, CLR_FG, CLR_BG, tw);
  } else {
    int nw = wTxt(g, st.name, npx, tw, npx == 16);
    txt(g, (TFT_W - nw) / 2, 27, st.name, npx, CLR_FG, CLR_BG, tw, npx == 16);
  }

  /* 台名下的细分隔线 */
  g->drawFastHLine(70, 48, 144, CLR_HAIR);

  /* ---------- 状态 / 台号 / 音量 ---------- */
  snprintf(idx, sizeof(idx), "%d/%d", g_cur + 1, g_n);
  uint16_t sc = (g_state == ST_PLAY) ? CLR_GREEN
              : (g_state == ST_FAIL ? CLR_WARN : CLR_DIM);
  g->fillCircle(10, 60, 2, sc);
  txt(g, 16, 55, stateEn(), 10, sc);
  txt(g, (TFT_W - wTxt(g, idx, 10, false)) / 2, 55, idx, 10, CLR_DIM);

  int barX = 206, barY = 58, barW = 70, barH = 5;
  g->fillRect(barX, barY, barW, barH, CLR_BARBG);
  int vw = (g_vol * (barW - 2)) / 21;
  if (vw > 0) g->fillRect(barX + 1, barY + 1, vw, barH - 2, CLR_FG);

  /* ---------- 署名（右下角） ---------- */
  const char* auth = "开发者：杨东风";
  txt(g, TFT_W - 2 - wTxt(g, auth, 10, false), 65, auth, 10, CLR_DIM2);

  g->endWrite();
  if (g_useSprite) spr.pushSprite(0, 0);
}

#endif

static void renderAll(bool force = false) {
  if (!force && millis() - g_uiAt < 300) return;
  g_uiAt = millis();
#if USE_TFT
  renderTFT();
#endif
}

/* ============================ 7. 播放控制 ============================ */

static void playStation(int idx) {
  if (!g_n) return;
  if (idx < 0)    idx = 0;
  if (idx >= g_n) idx = g_n - 1;

  g_cur   = idx;
  g_state = ST_CONNECT;
  g_playAt = millis();

  prefs.putInt("ch", g_cur);
  audio.stopSong();
  audio.connecttohost(g_st[g_cur].url);
  audio.setVolume(g_vol);
  renderAll(true);
}

/* 某个分组的第一台，找不到返回 -1 */
static int firstOfGroup(const char* grp) {
  for (int i = 0; i < g_n; ++i) {
    if (strcmp(g_st[i].group, grp) == 0) return i;
  }
  return -1;
}

/* 回到主页（长按旋钮触发） */
static void goHome() {
  g_mode = MODE_HOME;
  if (g_homeSel >= homeTabCount()) g_homeSel = 0;
  renderAll(true);
}

/* ESP32-audioI2S 回调（可选） */
void audio_info(const char* info) {
  Serial.print("[audio] ");
  Serial.println(info);
}

/* ============================ 8. setup / loop ============================ */

static void tftBoot(const char* s) {
#if USE_TFT
  lgfx::LovyanGFX* g = gfx;
  g->startWrite();
  g->fillScreen(CLR_BG);
  /* 四边框 + 四角块：用来判断画面是否偏移/被裁掉 */
  g->drawRect(0, 0, TFT_W, TFT_H, CLR_ACC);
  g->drawRect(1, 1, TFT_W - 2, TFT_H - 2, CLR_ACC);
  g->fillRect(0, 0, 8, 8, 0xF800);
  g->fillRect(TFT_W - 8, 0, 8, 8, 0x07E0);
  g->fillRect(0, TFT_H - 8, 8, 8, 0x001F);
  g->fillRect(TFT_W - 8, TFT_H - 8, 8, 8, 0xFFE0);
  tftText(g, 14, 6, s, true, CLR_FG);
  g->endWrite();
  if (g_useSprite) spr.pushSprite(0, 0);
#else
  (void)s;
#endif
}

/* 依次尝试 WIFI_LIST 里的每一组，上次连上的优先；每组最多等 perApMs */
static bool connectWiFi(uint32_t perApMs);
static void startConfigPortal();

/* ---------------- WiFi：硬编码列表 + 网页配网保存的网络 ---------------- */
#define MAX_STORED 6

static Preferences wprefs;
static String g_sSsid[MAX_STORED];
static String g_sPass[MAX_STORED];
static int    g_sN = 0;

struct TryAp { String ssid; String pass; };
static TryAp g_try[12];
static int   g_tryN = 0;

static void loadStored() {
  wprefs.begin("wifi", true);
  g_sN = constrain((int)wprefs.getInt("n", 0), 0, MAX_STORED);
  for (int i = 0; i < g_sN; ++i) {
    g_sSsid[i] = wprefs.getString(("s" + String(i)).c_str(), "");
    g_sPass[i] = wprefs.getString(("p" + String(i)).c_str(), "");
  }
  wprefs.end();
}

/* 新网络插到最前，最多存 6 组，同名覆盖 */
static void saveNetwork(const String& ssid, const String& pass) {
  wprefs.begin("wifi", false);
  int old = constrain((int)wprefs.getInt("n", 0), 0, MAX_STORED);

  String s[MAX_STORED], p[MAX_STORED];
  int n = 0;
  s[n] = ssid; p[n] = pass; ++n;
  for (int i = 0; i < old && n < MAX_STORED; ++i) {
    String a = wprefs.getString(("s" + String(i)).c_str(), "");
    if (a.length() == 0 || a == ssid) continue;
    s[n] = a;
    p[n] = wprefs.getString(("p" + String(i)).c_str(), "");
    ++n;
  }
  for (int i = 0; i < MAX_STORED; ++i) {
    wprefs.putString(("s" + String(i)).c_str(), i < n ? s[i] : String(""));
    wprefs.putString(("p" + String(i)).c_str(), i < n ? p[i] : String(""));
  }
  wprefs.putInt("n", n);
  wprefs.end();
}

static void buildTryList() {
  loadStored();
  g_tryN = 0;
  String last = prefs.getString("lastssid", "");

  auto add = [](const String& s, const String& p) {
    if (s.length() == 0) return;
    for (int i = 0; i < g_tryN; ++i) if (g_try[i].ssid == s) return;
    if (g_tryN < 12) { g_try[g_tryN].ssid = s; g_try[g_tryN].pass = p; ++g_tryN; }
  };

  for (int i = 0; i < g_sN; ++i) if (g_sSsid[i] == last) add(g_sSsid[i], g_sPass[i]);
  for (int i = 0; i < WIFI_N; ++i) if (String(WIFI_LIST[i].ssid) == last)
    add(WIFI_LIST[i].ssid, WIFI_LIST[i].pass);
  for (int i = 0; i < g_sN; ++i) add(g_sSsid[i], g_sPass[i]);
  for (int i = 0; i < WIFI_N; ++i) add(WIFI_LIST[i].ssid, WIFI_LIST[i].pass);
}

static bool tryAp(const String& ssid, const String& pass, uint32_t perApMs) {
  char msg[80];
  snprintf(msg, sizeof(msg), "Connecting %s ...", ssid.c_str());
  tftBoot(msg);
  Serial.printf("[wifi] try %s\n", ssid.c_str());

  WiFi.disconnect(true);
  delay(150);
  WiFi.begin(ssid.c_str(), pass.c_str());

  uint32_t t0 = millis();
  while (millis() - t0 < perApMs) {
    if (WiFi.status() == WL_CONNECTED) return true;
    if (WiFi.status() == WL_CONNECT_FAILED ||
        WiFi.status() == WL_NO_SSID_AVAIL) break;   // 附近没这个 AP，别干等
    delay(150);
  }
  return WiFi.status() == WL_CONNECTED;
}

static bool connectWiFi(uint32_t perApMs) {
  buildTryList();
  for (int i = 0; i < g_tryN; ++i) {
    if (tryAp(g_try[i].ssid, g_try[i].pass, perApMs)) {
      prefs.putString("lastssid", g_try[i].ssid);
      Serial.printf("[wifi] ok: %s  ip=%s\n",
                    g_try[i].ssid.c_str(), WiFi.localIP().toString().c_str());
      return true;
    }
  }
  Serial.println("[wifi] all failed");
  return false;
}

/* ---------------- 网页配网（手机连热点后打开 192.168.4.1） ---------------- */
static String htmlEsc(const String& s) {
  String o = s;
  o.replace("&", "&amp;");
  o.replace("'", "&#39;");
  o.replace("<", "&lt;");
  return o;
}

static String portalPage() {
  String h = F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Web Radio Setup</title><style>"
    "body{font-family:-apple-system,'PingFang SC',sans-serif;margin:0;background:#f5f6f8;color:#1b1b1f}"
    ".w{max-width:420px;margin:0 auto;padding:26px 18px}"
    "h1{font-size:20px;margin:6px 0 4px}p{color:#6b6c75;font-size:13px;margin:0 0 18px}"
    ".c{background:#fff;border-radius:14px;padding:18px;box-shadow:0 2px 12px rgba(0,0,0,.06)}"
    "label{display:block;font-size:13px;color:#4a4b55;margin:14px 0 6px}"
    "input{width:100%;box-sizing:border-box;padding:13px 14px;font-size:16px;"
    "border:1px solid #dfe1e6;border-radius:10px;outline:none}"
    "input:focus{border-color:#2a6fd6}"
    "button{width:100%;margin-top:20px;padding:14px;font-size:16px;border:0;border-radius:10px;"
    "background:#1b1b1f;color:#fff;font-weight:600}"
    ".n{font-size:12px;color:#8a8a92;margin-top:14px;line-height:1.7}"
    "</style></head><body><div class='w'>"
    "<h1>Web Radio</h1><p>Pick or type a 2.4G WiFi network, then save.</p><div class='c'>"
    "<form method='post' action='/save'>"
    "<label>Network name</label>"
    "<input name='ssid' list='ss' autocomplete='off' required placeholder='tap to select'>"
    "<datalist id='ss'>");

  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; ++i) {
    h += "<option value='" + htmlEsc(WiFi.SSID(i)) + "'>" + String(WiFi.RSSI(i)) + " dBm</option>";
  }
  WiFi.scanDelete();

  h += F("</datalist><label>Password</label>"
    "<input name='pass' type='password' autocomplete='off' placeholder='leave empty if open'>"
    "<button type='submit'>Save and reboot</button></form>"
    "<div class='n'>2.4G only. 5G networks will not connect.<br>"
    "The device reboots automatically after saving.</div></div></div></body></html>");
  return h;
}

/* ---------------- 自定义电台：NVS 持久化 + 网页管理 ---------------- */

static void loadUserStations() {
  g_userSta = "";
  File f = LittleFS.open(USER_STA_PATH, "r");
  if (!f) return;
  size_t n = f.size();
  if (n > 0 && n <= MAX_USER_BYTES) {
    char* t = (char*)malloc(n + 1);
    if (t) {
      size_t rd = f.readBytes(t, n);
      t[rd] = '\0';
      g_userSta = t;
      free(t);
    }
  }
  f.close();
  g_userSta.replace("\r", "");
}

static void saveUserStations() {
  File f = LittleFS.open(USER_STA_PATH, "w");
  if (!f) return;
  f.write((const uint8_t*)g_userSta.c_str(), g_userSta.length());
  f.close();
}

static int userCount() {
  int n = 0, s = 0;
  while (s < (int)g_userSta.length()) {
    int e = g_userSta.indexOf('\n', s);
    if (e < 0) e = g_userSta.length();
    if (e > s) n++;
    if (e >= (int)g_userSta.length()) break;
    s = e + 1;
  }
  return n;
}

/* 重建电台表：尽量保持当前播放的台（按 URL 匹配），失败则回到第一个 */
static void reloadStations() {
  String keepUrl;
  if (g_n > 0 && g_cur >= 0 && g_cur < g_n) keepUrl = g_st[g_cur].url;

  parseStations();

  g_cur = 0;
  if (keepUrl.length()) {
    for (int i = 0; i < g_n; ++i) {
      if (keepUrl == g_st[i].url) { g_cur = i; break; }
    }
  }
  if (g_sel >= g_n) g_sel = 0;
  if (g_homeSel >= homeTabCount()) g_homeSel = 0;
  prefs.putInt("ch", g_cur);
  renderAll(true);
}

/* 网页：电台管理（正常播放时访问 http://设备IP/） */
static String userPage() {
  String h = F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>电台管理</title><style>"
    "body{font-family:-apple-system,'PingFang SC',sans-serif;margin:0;background:#f2f3f5;color:#1b1b1f}"
    ".w{max-width:720px;margin:0 auto;padding:20px 14px 40px}"
    "h1{font-size:20px;margin:8px 0 4px}.sub{color:#787a83;font-size:13px;margin-bottom:16px}"
    ".c{background:#fff;border-radius:12px;padding:16px;margin-bottom:14px;box-shadow:0 1px 8px rgba(0,0,0,.06)}"
    "h2{font-size:14px;margin:0 0 10px;color:#4a4b55}"
    "label{display:block;font-size:13px;color:#4a4b55;margin:10px 0 5px}"
    "input,textarea{width:100%;box-sizing:border-box;padding:11px 12px;font-size:15px;"
    "border:1px solid #dcdee3;border-radius:9px;outline:none;font-family:inherit}"
    "input:focus,textarea:focus{border-color:#2a6fd6}"
    "textarea{min-height:96px;resize:vertical}"
    "button{width:100%;margin-top:14px;padding:12px;font-size:15px;border:0;border-radius:9px;"
    "background:#1b1b1f;color:#fff;font-weight:600}"
    "table{width:100%;border-collapse:collapse;font-size:13px}"
    "th,td{padding:9px 6px;border-bottom:1px solid #eef0f3;text-align:left;word-break:break-all}"
    "th{color:#787a83;font-weight:500}a{color:#c0392b;text-decoration:none;white-space:nowrap}"
    ".empty{color:#9a9ca4;font-size:13px;padding:14px 0}"
    "</style></head><body><div class='w'>");

  h += F("<h1>电台管理</h1><div class='sub'>内置 ");
  h += String(g_n - userCount());
  h += F(" 个电台 + 自定义 ");
  h += String(userCount());
  h += F(" 个（自定义台置顶显示，保存后立即生效）</div>");

  /* 已添加的自定义台 */
  h += F("<div class='c'><h2>自定义电台</h2>");
  if (userCount() == 0) {
    h += F("<div class='empty'>还没有自定义电台</div>");
  } else {
    h += F("<table><tr><th>台名</th><th>分组</th><th style='width:44px'></th></tr>");
    int id = 0, s = 0;
    while (s < (int)g_userSta.length()) {
      int e = g_userSta.indexOf('\n', s);
      if (e < 0) e = g_userSta.length();
      if (e > s) {
        String line = g_userSta.substring(s, e);
        int t1 = line.indexOf('\t');
        int t2 = line.indexOf('\t', t1 + 1);
        String nm = (t1 > 0) ? line.substring(0, t1) : line;
        String gp = (t1 > 0 && t2 > 0) ? line.substring(t1 + 1, t2) : String("自定义");
        h += F("<tr><td>");
        h += htmlEsc(nm);
        h += F("</td><td>");
        h += htmlEsc(gp);
        h += F("</td><td><a href='/del?id=");
        h += String(id);
        h += F("' onclick=\"return confirm('删除这个电台？')\">删除</a></td></tr>");
        id++;
      }
      if (e >= (int)g_userSta.length()) break;
      s = e + 1;
    }
    h += F("</table>");
  }
  h += F("</div>");

  /* 新增单个电台 */
  h += F("<div class='c'><h2>添加电台</h2>"
    "<form method='post' action='/add'>"
    "<label>台名</label><input name='name' required maxlength='40' placeholder='例如：深圳飞扬971'>"
    "<label>分组（留空则归入「自定义」）</label>"
    "<input name='group' maxlength='12' placeholder='自定义'>"
    "<label>流地址（http/https，mp3/aac/m3u8）</label>"
    "<input name='url' required maxlength='200' placeholder='http://example.com/stream.mp3'>"
    "<button type='submit'>添加并立即生效</button></form></div>");

  /* 批量导入（yoradio 式整表提交） */
  h += F("<div class='c'><h2>批量导入</h2>"
    "<form method='post' action='/bulk'>"
    "<label>每行一个，格式：台名 + Tab + 分组 + Tab + 地址</label>"
    "<textarea name='list' placeholder='深圳飞扬971&#9;自定义&#9;http://example.com/a.mp3'></textarea>"
    "<button type='submit'>用下面内容替换全部自定义台</button></form></div>");

  h += F("</div></body></html>");
  return h;
}

static void registerRoutes(bool portal) {
  if (portal) {
    g_srv.on("/", HTTP_GET, []() {
      g_srv.send(200, "text/html; charset=utf-8", portalPage());
    });
    g_srv.on("/save", HTTP_POST, []() {
      String ssid = g_srv.arg("ssid");
      String pass = g_srv.arg("pass");
      if (ssid.length() == 0) {
        g_srv.send(400, "text/plain; charset=utf-8", "SSID is required");
        return;
      }
      saveNetwork(ssid, pass);
      g_srv.send(200, "text/html; charset=utf-8",
        "<meta charset='utf-8'><div style='font-family:sans-serif;padding:44px;text-align:center'>"
        "<h2>Saved</h2><p style='color:#6b6c75'>Rebooting, please wait...</p></div>");
      delay(1500);
      ESP.restart();
    });
    g_srv.onNotFound([]() {
      g_srv.sendHeader("Location", "http://192.168.4.1/", true);
      g_srv.send(302, "text/plain", "");
    });
    return;
  }

  g_srv.on("/", HTTP_GET, []() {
    g_srv.send(200, "text/html; charset=utf-8", userPage());
  });

  g_srv.on("/add", HTTP_POST, []() {
    String nm = g_srv.arg("name");  nm.trim();
    String gp = g_srv.arg("group"); gp.trim();
    String u  = g_srv.arg("url");   u.trim();
    if (nm.length() && u.length()) {
      if (gp.length() == 0) gp = "自定义";
      String line = nm + "\t" + gp + "\t" + u;
      if (userCount() < MAX_USER &&
          g_userSta.length() + line.length() + 2 <= MAX_USER_BYTES) {
        if (g_userSta.length()) g_userSta += "\n";
        g_userSta += line;
        saveUserStations();
        reloadStations();
      }
    }
    g_srv.sendHeader("Location", "/", true);
    g_srv.send(302, "text/plain", "");
  });

  g_srv.on("/del", HTTP_GET, []() {
    int id = g_srv.arg("id").toInt();
    String out;
    int idx = 0, s = 0;
    while (s < (int)g_userSta.length()) {
      int e = g_userSta.indexOf('\n', s);
      if (e < 0) e = g_userSta.length();
      if (e > s) {
        if (idx != id) {
          if (out.length()) out += "\n";
          out += g_userSta.substring(s, e);
        }
        idx++;
      }
      if (e >= (int)g_userSta.length()) break;
      s = e + 1;
    }
    g_userSta = out;
    saveUserStations();
    reloadStations();
    g_srv.sendHeader("Location", "/", true);
    g_srv.send(302, "text/plain", "");
  });

  g_srv.on("/bulk", HTTP_POST, []() {
    String t = g_srv.arg("list");
    t.replace("\r", "");
    while (t.endsWith("\n")) t.remove(t.length() - 1);
    if (t.length() > MAX_USER_BYTES) t = t.substring(0, MAX_USER_BYTES);
    /* 最多保留 MAX_USER 行 */
    int cnt = 0, pos = -1;
    while (true) {
      int e = t.indexOf('\n', pos + 1);
      if (e < 0) break;
      if (++cnt >= MAX_USER) { t = t.substring(0, e); break; }
      pos = e;
    }
    g_userSta = t;
    saveUserStations();
    reloadStations();
    g_srv.sendHeader("Location", "/", true);
    g_srv.send(302, "text/plain", "");
  });

  g_srv.onNotFound([]() {
    g_srv.sendHeader("Location", "/", true);
    g_srv.send(302, "text/plain", "");
  });
}

static void startConfigPortal() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);

  char apName[32];
  snprintf(apName, sizeof(apName), "WebRadio-%04X", (uint16_t)(ESP.getEfuseMac() & 0xFFFF));
  WiFi.softAP(apName);

  char tip[64];
  snprintf(tip, sizeof(tip), "SETUP: join %s", apName);
  tftBoot(tip);
  Serial.printf("[portal] ssid=%s  http://192.168.4.1\n", apName);

  g_portalMode = true;
  g_dns.start(53, "*", WiFi.softAPIP());

  registerRoutes(true);
  g_srv.begin();

  uint32_t t0 = millis();
  while (millis() - t0 < 10UL * 60UL * 1000UL) {   // 10 分钟无人配网则重启
    g_dns.processNextRequest();
    g_srv.handleClient();
    delay(2);
  }
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  delay(200);

  encVol.begin(); encCh.begin();
  btnVol.begin(); btnCh.begin();

#if USE_TFT
  tft.init();
  tft.setRotation(TFT_ROT);
  tft.setBrightness(TFT_BL_LEVEL);   /* 背光亮度 */
  spr.setColorDepth(16);
  if (spr.createSprite(TFT_W, TFT_H)) {
    g_useSprite = true;
    gfx = &spr;
  }
  tftBoot("Loading stations...");
#endif

  if (!LittleFS.begin(true, "/littlefs", 10, "userdata"))
    Serial.println("[fs] LittleFS mount failed");
  loadUserStations();
  loadFav();
  parseStations();
  Serial.printf("stations: %d (custom %d)\n", g_n, userCount());

  prefs.begin("radio", false);
  g_vol = prefs.getInt("vol2", 21);   // 换新键名，避免沿用旧固件存的低音量
  g_cur = prefs.getInt("ch", 0);
  if (g_cur < 0 || g_cur >= g_n) g_cur = 0;

  audio.setPinout(PIN_BCLK, PIN_LRC, PIN_DIN);
  audio.setVolume(g_vol);

  char buf[64];
  snprintf(buf, sizeof(buf), "%d stations, connecting WiFi...", g_n);
  tftBoot(buf);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  /* 开机时按住「选台」编码器的按键不放 = 强制进入配网 */
  bool forcePortal = (digitalRead(ENC2_SW) == LOW);
  if (!forcePortal) connectWiFi(9000);

  if (forcePortal || WiFi.status() != WL_CONNECTED) {
    startConfigPortal();          /* 内部是死循环，保存后自动重启 */
  }

  /* 正常模式：启动常驻 Web 服务，浏览器访问设备 IP 即可增删电台 */
  registerRoutes(false);
  g_srv.begin();
  Serial.printf("[web] http://%s/\n", WiFi.localIP().toString().c_str());

  /* https 流需要正确时间，先对时（失败也不影响 http 电台） */
  configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org");

  playStation(g_cur);
}

void loop() {
  audio.loop();
  g_srv.handleClient();          /* 电台管理页：不影响音频播放 */

  /* --- 整屏 1fps 刷新 --- */
  static uint32_t fullAt = 0;
  if (millis() - fullAt >= 1000) {
    fullAt = millis();
    renderAll(true);
  }

  encVol.poll(); encCh.poll();
  btnVol.poll(); btnCh.poll();

  /* --- 音量 --- */
  int d = encVol.take();
  if (d) {
    g_vol = constrain(g_vol + d, 0, 21);
    audio.setVolume(g_vol);
    prefs.putInt("vol", g_vol);
    renderAll(true);
  }

  /* --- 旋钮：主页选分组；选台模式滚动列表；平时调音量 --- */
  d = encCh.take();
  if (d && g_mode == MODE_HOME) {
    int n = homeTabCount();
    g_homeSel = ((g_homeSel + d) % n + n) % n;
    renderAll(true);
  } else if (d && g_n > 0) {
    if (g_mode == MODE_SELECT) {
      /* 快速旋转自动加速：1635 个台也能很快翻到底 */
      uint32_t now = millis();
      int step = 1;
      if      (now - g_lastDet < 40)  step = 25;
      else if (now - g_lastDet < 90)  step = 8;
      else if (now - g_lastDet < 160) step = 3;
      g_lastDet = now;

      g_sel += d * step;
      int ln = g_listFav ? g_favN : g_n;
      if (ln > 0) {
        g_sel %= ln;                 /* 双向循环，任何台都能转到 */
        if (g_sel < 0) g_sel += ln;
      }
    } else {
      g_vol = constrain(g_vol + d, 0, 21);
      audio.setVolume(g_vol);
      prefs.putInt("vol2", g_vol);
    }
    renderAll(true);
  }

  /* --- 按键 --- */
  if (btnVol.shortPress()) {          // 备用旋钮：列表里打星，其他时候暂停 / 继续
    if (g_mode == MODE_SELECT) {
      int ln = g_listFav ? g_favN : g_n;
      if (ln > 0) {
        int k = ((g_sel % ln) + ln) % ln;
        int sid = g_listFav ? g_favIdx[k] : k;
        if (isFav(g_st[sid].url)) delFav(g_st[sid].url);
        else                      addFav(g_st[sid].url);
        saveFav();
        if (g_listFav) {
          buildFavList();
          if (g_sel >= g_favN) g_sel = g_favN ? g_favN - 1 : 0;
        }
      }
    } else {
      audio.pauseResume();
      g_state = (g_state == ST_PAUSE) ? ST_PLAY : ST_PAUSE;
    }
    renderAll(true);
  }
  if (btnCh.shortPress()) {
    if (g_mode == MODE_HOME) {
      if (g_homeSel == 3) {                  // 收藏夹入口
        buildFavList();
        if (g_favN > 0) {
          audio.stopSong();
          g_state   = ST_IDLE;
          g_listFav = true;
          g_mode    = MODE_SELECT;
          g_sel     = 0;
          g_lastDet = 0;
        }
      } else {                              // 选中分组 = 进入该组第一台
        int idx = firstOfGroup(homeTabName(g_homeSel));
        if (idx >= 0) {
          g_mode = MODE_NORMAL;
          playStation(idx);
        }
      }
    } else if (g_mode == MODE_SELECT) {     // 再按一次 = 确认播放
      if (g_listFav && g_favN == 0) {
        goHome();
      } else {
        g_mode = MODE_NORMAL;
        playStation(g_listFav ? g_favIdx[g_sel] : g_sel);
      }
    } else {                                // 按下 = 进入选台列表
      audio.stopSong();                     // 先停台，选台时不再占网络
      g_state   = ST_IDLE;
      g_listFav = false;
      g_mode    = MODE_SELECT;
      g_sel     = g_cur;
      g_lastDet = 0;                        // 复位加速计时，避免第一格就跳很远
    }
    renderAll(true);
  }
  if (btnCh.longPress() && g_mode != MODE_HOME) {
    goHome();                         /* 长按 = 回到主页 */
  }

  /* --- 状态刷新 --- */
  if (g_state == ST_CONNECT) {
    if (audio.isRunning()) {
      g_state = ST_PLAY;
      renderAll(true);
    } else if (millis() - g_playAt > 15000) {
      g_state = ST_FAIL;
      renderAll(true);
    }
  }

  /* --- WiFi 断线重连：每 20 秒按 WiFi 列表重试一轮 --- */
  static uint32_t lastChk = 0;
  if (WiFi.status() != WL_CONNECTED && millis() - lastChk > 20000) {
    lastChk = millis();
    renderAll(true);
    if (connectWiFi(8000)) playStation(g_cur);
  }

  renderAll();
}

/* ============================================================================
 *  电台数据：台名 \t 分组 \t 地址
 *  来源：全国广播_实测可用 / 国外广播顺畅版（2026-11-29）
 *        本地探活-快(300ms内) / 本地探活-中(300~900ms)（2026-11-30）
 *        以及追加的「国际台」精选（CRI / BBC / NHK / VOA 等）
 *  已按台名去重；同名时优先保留直连流而不是 m3u8
 * ==========================================================================*/

const char STATION_DATA[] = R"STN(
電聲電臺	港澳台频道	http://59.120.102.91:8000/OnAir
陽光電臺	港澳台频道	http://202.39.43.67:1935/live/RA000079/chunklist.m3u8
漢聲調頻	港澳台频道	http://202.39.43.67:1935/live/RA000076/chunklist.m3u8
臺北流行音樂廣播	港澳台频道	http://202.39.43.67:1935/live/RA000080/chunklist.m3u8
A-Line Radio	港澳台频道	http://202.39.43.67:1935/live/RA000001/chunklist.m3u8
漢聲中波	港澳台频道	http://202.39.43.67:1935/live/RA000074/chunklist.m3u8
金聲廣播電臺	港澳台频道	http://60.249.186.105:9000/;
新竹勞工之聲	港澳台频道	http://202.39.43.67:1935/live/RA000101/chunklist.m3u8
新竹好聽廣播電臺	港澳台频道	http://202.39.43.67:1935/live/RA000124/chunklist.m3u8
佳音經典音樂網	港澳台频道	https://stream.ginnet.cloud/live0119lo-p4rb/_definst_/classic/playlist.m3u8
臺北廣播電臺	港澳台频道	https://stream.ginnet.cloud/live0130lo-yfyo/_definst_/fm/playlist.m3u8
佳音音樂網	港澳台频道	https://stream.ginnet.cloud/live0119lo-p4rb/_definst_/modern/playlist.m3u8
人人電臺 好事聯播網FM98.9	港澳台频道	http://202.39.43.67:1935/live/RA000013/chunklist.m3u8
世新廣播電臺-2	港澳台频道	https://stream.ginnet.cloud/live0115lo-89xv/_definst_/am729/playlist.m3u8
好事聯播網 高雄港都	港澳台频道	http://202.39.43.67:1935/live/RA000012/chunklist.m3u8
雲端新廣播	港澳台频道	http://test.taiwan-radio.tw:8000/KS.FM99.5
Beautiful Life TV 美好人生	港澳台频道	https://5ddce30eb4b55.streamlock.net/bltvhd/bltv1/playlist.m3u8
好事聯播網 蓮花電臺	港澳台频道	http://202.39.43.67:1935/live/RA000011/chunklist.m3u8
香港電臺第五臺	港澳台频道	https://rthkradio5-live.akamaized.net/hls/live/2040081/radio5/index_64_a.m3u8
香港電臺普通話臺	港澳台频道	https://rthkradiopth-live.akamaized.net/hls/live/2040082/radiopth/index_64_a.m3u8
香港電臺第二臺	港澳台频道	https://rthkradio2-live.akamaized.net/hls/live/2040078/radio2/index_64_a.m3u8
香港電臺第一臺	港澳台频道	https://rthkradio1-live.akamaized.net/hls/live/2035313/radio1/index_64_a.m3u8
香港電臺第六臺	港澳台频道	https://rthkradiocnrhk-live.akamaized.net/hls/live/2046111/radiocnrhk/index_64_a.m3u8
良友電臺友音樂頻道	港澳台频道	https://c25.radioboss.fm:8334/stream
正聲綜合	港澳台频道	http://flv.ccdntech.com/live/_definst_/mp4:vod117_Live/live2/playlist.m3u8
桃園GO GO104.3	港澳台频道	https://stream.ginnet.cloud/live0119lo-p4rb/_definst_/fm1043/chunklist_w1108784103.m3u8
世新廣播電臺-1	港澳台频道	https://stream.ginnet.cloud/live0115lo-89xv/_definst_/fm881/playlist.m3u8
牽手之聲網路臺	港澳台频道	http://us3.internet-radio.com:8232/stream
Classical 古典音樂臺 FM 97.7	港澳台频道	http://59.120.88.155:8000/live.mp3
城市廣播網-城市廣播	港澳台频道	http://fm929.cityfm.tw:8080/929.mp3
FM 90.5 大樹下電臺	港澳台频道	http://60.250.148.112:8000/live
新客家廣播電臺	港澳台频道	http://live.fm935newhakka.com.tw:5006/live
新聲廣播FM99.3	港澳台频道	http://test.taiwan-radio.tw:8000/HC.FM99.3
電臺測試2	港澳台频道	http://125.227.87.206:8000/SuperUS
彰化 友廣播電臺 FM97.3	港澳台频道	http://43.254.16.40:8000/CH.FM97.3
寶島聯播網	港澳台频道	http://125.227.87.206:8000/FM98.5
南方之音	港澳台频道	http://43.254.16.40:8000/KS.FM89.3
CanCheers	港澳台频道	https://us3.internet-radio.com/proxy/cancheers?mp=/stream
彰化花園廣播電臺	港澳台频道	http://211.72.215.231:8000/OnAir
臺北健康電臺	港澳台频道	http://fm901.cityfm.tw:8080/901.mp3
TVBS-Asia 綜合臺	港澳台频道	http://38.64.72.148/hls/modn/list/4005/playlist.m3u8
香港電臺第四臺	港澳台频道	https://rthkradio4-live.akamaized.net/hls/live/2040080/radio4/index_64_a.m3u8
香港新城電臺知訊臺	港澳台频道	https://1603884249.rsc.cdn77.org/1603884249/index.m3u8
香港新城電臺財經臺	港澳台频道	https://1716664847.rsc.cdn77.org/1716664847/tracks-a1/mono.ts.m3u8
香港電臺第三臺	港澳台频道	https://rthkaudio3-lh.akamaihd.net/i/radio3_1@355866/index_56_a-p.m3u8
RADIO MARIA MACAU	港澳台频道	http://dreamsiteradiocp2.com:8038/stream
101.1 BIG HEART FM	港澳台频道	http://162.220.162.10:8011/stream
好家庭廣播電臺(Classical 臺中古典音樂臺)	港澳台频道	http://test.taiwan-radio.tw:8000/TC.FM97.7
城市廣播網-大苗栗廣播	港澳台频道	https://fm983.cityfm.com.tw:8083/983
燕聲AM1242	港澳台频道	http://test.taiwan-radio.tw:8000/HL.AM1242
大愛網路電臺	港澳台频道	http://test.taiwan-radio.tw:8000/DaAiRadio
嘉義之音	港澳台频道	http://test.taiwan-radio.tw:8000/CY.FM91.3
益世廣播電臺	港澳台频道	http://210.209.16.1:1935/YSLive/YSLive/playlist.m3u8
華聲1臺 AM1152	港澳台频道	http://43.254.16.40:8000/TP.AM1152
農鄉廣播電臺	港澳台频道	http://test.taiwan-radio.tw:8000/YL.FM106.3
天南AM999	港澳台频道	http://43.254.16.40:8000/TP.AM999
彰化國聲廣播AM1179	港澳台频道	http://test.taiwan-radio.tw:8000/CH.AM1179
彰化關懷電臺	港澳台频道	http://test.taiwan-radio.tw:8000/CH.FM91.1
基隆輕鬆電臺 Chillax Radio	港澳台频道	http://n03.rcs.revma.com/k41z6wadu5hvv
燕聲AM1044	港澳台频道	http://test.taiwan-radio.tw:8000/HL.AM1044
先聲廣播電臺 (基北桃竹苗)	港澳台频道	http://43.254.16.40:8000/TY.AM774
每日廣播公司SAKURA RADIO	港澳台频道	http://test.taiwan-radio.tw:8000/TC.FM98.7
臺灣廣播 臺中臺	港澳台频道	http://test.taiwan-radio.tw:8000/TC.AM774
勝利之聲AM756	港澳台频道	http://test.taiwan-radio.tw:8000/PH.AM756
臺灣廣播 大溪二臺	港澳台频道	http://43.254.16.40:8000/TY.AM1062
Nei-Di's ACG Music	港澳台频道	http://neidi.homeip.net:8080/;
臺灣廣播 松嶺臺	港澳台频道	http://test.taiwan-radio.tw:8000/NT.AM630
寶島客家廣播電臺	港澳台频道	http://taiwan-radio.tw:8000/TP.FM93.7
苗栗客家文化廣播電臺	港澳台频道	http://test.taiwan-radio.tw:8000/ML.FM91.7
城市廣播網-臺南知音	港澳台频道	http://fm971.cityfm.tw:8080/971.mp3
大千電臺	港澳台频道	http://taiwan-radio.tw:8000/ML.FM97.1
天聲AM1215	港澳台频道	http://test.taiwan-radio.tw:8000/ML.AM1215
濁水溪FM90.1	港澳台频道	http://test.taiwan-radio.tw:8000/YL.FM90.1
臺視新聞臺	港澳台频道	https://live.wcetv.com/hls/master-ttvnews.m3u8
良友電臺同行頻道	港澳台频道	https://c23.radioboss.fm/stream/194
太陽電臺	港澳台频道	http://211.20.119.102:8081/
屏東大武山廣播	港澳台频道	http://59.120.255.171:8081/
竹塹廣播電臺	港澳台频道	http://211.72.230.118:8081/
臺中廣播	港澳台频道	http://211.20.119.101:8081/
下港之聲FM90.5	港澳台频道	http://59.120.255.155:8081/
https://www.csbc.com.tw	港澳台频道	http://flv.ccdntech.com/live/_definst_/mp4:vod117_Live/live1/playlist.m3u8
嘉義環球廣播	港澳台频道	http://60.248.53.115:8081/
佳音電臺 90.9 FM	港澳台频道	https://stream.ginnet.cloud/live0119lo-p4rb/_definst_/fm909/playlist.m3u8
臺北電臺AM	港澳台频道	https://stream.ginnet.cloud/live0130lo-yfyo/_definst_/am/playlist.m3u8
幸福廣播電臺TR Radio FM102.5	港澳台频道	http://61.218.61.251:8080/
苗栗正義電臺	港澳台频道	http://211.20.119.103:8081/
屏東之聲廣播電臺FM92.5	港澳台频道	http://59.120.255.169:8081/
噶瑪蘭廣播電臺	港澳台频道	http://61.220.209.152:8081/
臺中歡喜之聲FM105.5	港澳台频道	http://59.125.41.65:8081/
凱旋廣播電臺	港澳台频道	http://59.125.209.209:8081/
潮州之聲	港澳台频道	http://59.120.255.170:8081/
RTI 臺灣之音	港澳台频道	https://streamak0138.akamaized.net/live0138lh-mbm9/_definst_/rti3/chunklist.m3u8
資悠網路廣播實驗電臺	港澳台频道	http://test.taiwan-radio.tw:8000/GUIDECast.AH
栗子的輕音樂	港澳台频道	https://lizeradio.com/radio/stream
美聲廣播電臺	港澳台频道	http://1.34.23.16:8080/broadwavehigh.mp3
Pet Club TV 寵物臺	港澳台频道	https://petclub-samsungaus.amagi.tv/playlist.m3u8
CGNTV 中文臺	港澳台频道	https://d3e05csss9c272.cloudfront.net/out/v1/f0bf71c57581470fb9379f603e8f5d83/CGNWebLiveCN.m3u8
中国之声	国内频道	https://lhttp.qtfm.cn/live/15318317/64k.mp3
CMG环球资讯广播	国内频道	https://sk.cri.cn/905.m3u8
经典音乐广播	国内频道	http://satellitepull.cnr.cn/live/wxdszs/playlist.m3u8?wsSession=d8a4b41c6557ba30cfeebcdb-174709298057895&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
经济之声	国内频道	https://satellitepull.cnr.cn/live/wxjjzs/playlist.m3u8?wsSession=5849bb6c90cf7fc1a7e3eae9-174908108209742&wsIPSercert=f7b6cfa8467acd0836b62cf14aa786d3
中国交通广播长三角频率	国内频道	https://rscdn.ajmide.com/r_2919/nglive_2919.m3u8
中国交通广播	国内频道	https://ngcdn002.cnr.cn/live/gsgljtgb/index.m3u8
音乐之声	国内频道	http://antiserver.kuwo.cn/anti.s?rid=MUSIC_190038250&response=res&format=mp3|aac&type=convert_url&br=128kmp3&agent=iPhone&callback=getlink&jpcallback=getlink.mp3
CRI中文环球广播	国内频道	http://sk.cri.cn/hyhq.m3u8
文艺之声	国内频道	http://satellitepull.cnr.cn/live/wxwyzs/playlist.m3u8?wsSession=d8b4488aebb72eb396f72a83-174705706427289&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
中国乡村之声	国内频道	http://satellitepull.cnr.cn/live/wxxczs/playlist.m3u8?wsSession=91f6d734b85656e7f586e4ea-174708860424584&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
民族之声	国内频道	https://satellitepull.cnr.cn/live/wxmzzs/playlist.m3u8?wsSession=a919bd0baf31a1a6f3966f08-174761703245334&wsIPSercert=270c8446fe14303f2433a2f164ccd9e5
老年之声	国内频道	http://satellitepull.cnr.cn/live/wxlnzs/playlist.m3u8?wsSession=b560e2b8d5c24aef0be2a5c7-174709253203252&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
鹿泉区犀牛电台	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2572/64.m3u8
三河综合广播	国内频道	https://jwcdnqx.hebyun.com.cn/live/jiyunsanhe1/1500k/tzwj_video.m3u8
太谷综合广播	国内频道	https://p2.vzan.com/slowlive/933376641866061786/live.m3u8
邯郸新闻综合广播	国内频道	https://lhttp.qingting.fm/live/5072/64k.mp3
邯郸音乐广播	国内频道	https://lhttp.qtfm.cn/live/4601/64k.mp3
丰宁综合广播	国内频道	http://jwcdnqx.hebyun.com.cn/live/fengningguangbo/1500k/tzwj_video.m3u8
临汾交通文艺广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2515/64.m3u8?transcode=ts
太原综合广播	国内频道	http://live.xmcdn.com/live/888/64.m3u8
河北交通广播	国内频道	https://radio.pull.hebtv.com/live/hebjt.m3u8
邯郸都市生活广播	国内频道	https://lhttp.qtfm.cn/live/3951/64k.mp3
邯郸交通广播	国内频道	https://lhttp.qtfm.cn/live/3950/64k.mp3
张家口旅游广播	国内频道	http://lhttp.qingting.fm/live/5021507/64k.mp3
北京北京音乐广播	国内频道	https://brtv-radiolive.rbc.cn/alive/fm974.m3u8
永宁电台 银川经典音乐广播	国内频道	https://rscdn.ajmide.com/r_2023/nglive_2023.m3u8
保定1058飞扬调频汽车音乐广播	国内频道	http://jwcdnqx.hebyun.com.cn/live/fytp1058/1500k/tzwj_video.m3u8
兴和综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2907/64.m3u8?transcode=ts
平泉综合广播	国内频道	http://jwcdnqx.hebyun.com.cn/live/pqgbdt/1500k/tzwj_video.m3u8
河北经济广播	国内频道	https://radio.pull.hebtv.com/live/hebjj.m3u8
河北旅游广播Hopei Travel Radio	国内频道	http://ls.qingting.fm/live/1651.m3u8
临汾综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2514/64.m3u8?transcode=ts
临汾音乐广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2516/64.m3u8?transcode=ts
张家口综艺广播	国内频道	https://lhttp.qtfm.cn/live/5021910/64k.mp3
河北农民广播	国内频道	https://radio.pull.hebtv.com/live/hebnczx.m3u8
北京北京城市广播	国内频道	https://brtv-radiolive.rbc.cn/alive/fm1073.m3u8
张家口综合广播	国内频道	https://rscdn.ajmide.com/r_2921/nglive_2921.m3u8
河北文艺广播	国内频道	https://radio.pull.hebtv.com/live/hebwy.m3u8
任丘新闻综合广播	国内频道	http://jwcdnqx.hebyun.com.cn/live/rqgb/1500k/tzwj_video.m3u8
中国交通广播河北	国内频道	https://rscdn.ajmide.com/r_1968/nglive_1968.m3u8
河北综合广播	国内频道	https://radio.pull.hebtv.com/live/hebzh.m3u8
北京北京新闻广播	国内频道	https://brtv-radiolive.rbc.cn/alive/fm945.m3u8
北京京津冀之声	国内频道	https://brtv-radiolive.rbc.cn/alive/fm1006.m3u8
张家口城市生活广播	国内频道	https://rscdn.ajmide.com/r_1806/nglive_1806.m3u8
北京北京交通广播	国内频道	https://brtv-radiolive.rbc.cn/alive/fm1039.m3u8
肃宁综合广播	国内频道	https://lhttp.qtfm.cn/live/20500183/64k.mp3
乌海蒙语综合广播	国内频道	http://live.wuhainews.org.cn/aac_myzhgb/sd/live.m3u8
河北旅游文化广播	国内频道	https://radio.pull.hebtv.com/live/hebly.m3u8
邯郸经济文艺广播	国内频道	https://lhttp.qingting.fm/live/4601/64k.mp3
北京北京文艺广播	国内频道	https://brtv-radiolive.rbc.cn/alive/fm876.m3u8
大同交通广播	国内频道	http://lhttp.qingting.fm/live/5022396/64k.mp3
山西健康之声	国内频道	https://lhttp-hw.qtfm.cn/live/20470/64k.mp3?
鄂尔多斯汉语综合广播	国内频道	https://live.nxw.org.cn/lsdream/oRu0aoe/4096/live.m3u8
鄂尔多斯蒙语综合广播	国内频道	http://lhttp.qingting.fm/live/20348/64k.mp3
山西综合广播	国内频道	https://lhttp.qtfm.cn/live/20491/64k.mp3?app
鄂尔多斯文体交通广播	国内频道	https://live.nxw.org.cn/lsdream/H2qFv3M/1000/live.m3u8
太原交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/4900/64k.mp3
怀柔综合广播	国内频道	https://pili-live-hls-bjhr-tv.huairtv.com/bjhr-tv/FM101.m3u8?sign=7f858402fef017cb7676deacd1835b4f&t=69bb65a3
阳泉综合广播	国内频道	http://lhttp.qingting.fm/live/15318568/64k.mp3
北京顺义区广播	国内频道	https://livesy.chinamcache.com/live/gb01.m3u8
北京延庆之声	国内频道	https://videoplaynew.yanqingrmzx.com/yq/gb.m3u8
通辽交通文艺广播	国内频道	https://video.tongliaowang.com:2443/live/cid5.m3u8
通辽蒙语综合广播	国内频道	https://video.tongliaowang.com:2443/live/cid3.m3u8
山西经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/20501/64k.mp3
山西交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/20007/64k.mp3
太原老年之声	国内频道	http://lhttp.qingting.fm/live/20211701/64k.mp3
山西文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/20485/64k.mp3
垣曲人民广播	国内频道	https://lhttp.qingting.fm/live/20500090/64k.mp3
大兴区人民广播	国内频道	http://lhttp.qingting.fm/live/5021739/64k.mp3
山西音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/4932/64k.mp3
长治综合广播	国内频道	https://lhttp.qtfm.cn/live/5021874/64k.mp3
献县人民广播	国内频道	http://lhttp.qingting.fm/live/5022603/64k.mp3
抗大之声	国内频道	https://lhttp-hw.qtfm.cn/live/20500096/64k.mp3
张家口农业经济广播	国内频道	https://lhttp.qtfm.cn/live/5021507/64k.mp3
太原经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/4018/64k.mp3
平定综合广播 经典流行	国内频道	https://lhttp-hw.qtfm.cn/live/5022407/64k.mp3
城市音乐广播	国内频道	https://lhttp.qingting.fm/live/20500196/64k.mp3
山西农村广播	国内频道	https://lhttp-hw.qtfm.cn/live/1186/64k.mp3
河间综合广播	国内频道	https://lhttp.qtfm.cn/live/15318503/64k.mp3
津南之声	国内频道	http://play.jinnantv.top/live/JNTV2.m3u8
成安综合广播久久金曲	国内频道	https://lhttp-hw.qtfm.cn/live/20211694/64k.mp3
衡水交通评书广播	国内频道	https://lhttp.qtfm.cn/live/5021940/64k.mp3
唐山音乐广播	国内频道	http://lhttp.qingting.fm/live/4871/64k.mp3
内蒙古城乡生活广播	国内频道	http://lhttp.qingting.fm/live/1888/64k.mp3
张家口986音乐广播	国内频道	https://lhttp.qtfm.cn/live/5021801/64k.mp3
涞水县流行音乐广播999正青春	国内频道	https://lhttp-hw.qtfm.cn/live/20211620/64k.mp3
天津新闻广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022134/64k.mp3
邯郸交通音乐广播	国内频道	https://lhttp.qingting.fm/live/3950/64k.mp3
乌海交通音乐广播	国内频道	https://lhttp.qingting.fm/live/15318704/64k.mp3
任丘综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022470/64k.mp3
天津静海区广播	国内频道	http://lhttp.qingting.fm/live/20212227/64k.mp3
山西故事广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022511/64k.mp3
衡水文艺广播	国内频道	https://lhttp.qtfm.cn/live/5021857/64k.mp3
吕梁综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/4020/64k.mp3
霸州市融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211658/64k.mp3
包头城乡广播	国内频道	https://lhttp-hw.qtfm.cn/live/1892/64k.mp3
故城县经典音乐	国内频道	http://lhttp.qingting.fm/live/20212269/64k.mp3?
内蒙古新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/1883/64k.mp3
太原音乐广播	国内频道	https://lhttp.qingting.fm/live/1185/64k.mp3
定州融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211638/64k.mp3
巴彦淖尔交通广播	国内频道	https://lhttp.qtfm.cn/live/1895/64k.mp3
北京新闻广播	国内频道	https://lhttp.qtfm.cn/live/339/64k.mp3
内蒙古交通之声	国内频道	https://lhttp-hw.qtfm.cn/live/1884/64k.mp3
赤峰蒙语广播	国内频道	https://lhttp-hw.qtfm.cn/live/1897/64k.mp3
巴彦淖尔综合广播	国内频道	https://lhttp.qtfm.cn/live/1893/64k.mp3
京津冀之声	国内频道	https://lhttp.qtfm.cn/live/5022463/64k.mp3
唐山曹妃甸之声	国内频道	https://lhttp.qtfm.cn/live/1660/64k.mp3
山西广播电视台故事广播	国内频道	http://lhttp.qingting.fm/live/5022511/64k.mp3
内蒙古文艺之声	国内频道	http://lhttp.qingting.fm/live/1886/64k.mp3
廊坊戏曲广播	国内频道	http://lhttp.qingting.fm/live/20211678/64k.mp3
固安综合广播 1079音乐有话说	国内频道	https://lhttp-hw.qtfm.cn/live/20211619/64k.mp3
廊坊综合广播	国内频道	https://lhttp.qingting.fm/live/3948/64k.mp3
崇礼综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500100/64k.mp3
任丘人民广播	国内频道	http://lhttp.qingting.fm/live/5022470/64k.mp3
包头综合广播	国内频道	https://lhttp.qingting.fm/live/1889/64k.mp3
包头蒙语广播	国内频道	https://lhttp.qingting.fm/live/1891/64k.mp3
魏县人民广播	国内频道	http://lhttp.qingting.fm/live/20212412/64k.mp3
内蒙古蒙语广播	国内频道	https://lhttp-hw.qtfm.cn/live/1882/64k.mp3
巴彦淖尔文艺生活广播	国内频道	https://lhttp.qtfm.cn/live/1894/64k.mp3
廊坊交通长书广播	国内频道	http://lhttp.qingting.fm/live/3948/64k.mp3
武安人民广播	国内频道	http://lhttp.qingting.fm/live/5022474/64k.mp3
固安县融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500225/64k.mp3
唐山综合广播	国内频道	https://lhttp.qtfm.cn/live/1657/64k.mp3
吕梁交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/4899/64k.mp3
内蒙古农村牧区广播	国内频道	https://lhttp-hw.qtfm.cn/live/1888/64k.mp3
唐山经济广播	国内频道	https://lhttp.qtfm.cn/live/15318431/64k.mp3
涿州综合广播年代音乐959	国内频道	https://lhttp.qtfm.cn/live/5021381/64k.mp3
唐山交通文艺广播	国内频道	https://lhttp.qtfm.cn/live/1659/64k.mp3
承德综合广播	国内频道	https://lhttp.qtfm.cn/live/20500052/64k.mp3
承德交通文艺广播	国内频道	https://lhttp.qtfm.cn/live/15318216/64k.mp3
包头交通广播	国内频道	https://lhttp.qingting.fm/live/1890/64k.mp3
大兴安岭综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500057/64k.mp3
内蒙古音乐之声	国内频道	https://lhttp-hw.qtfm.cn/live/1886/64k.mp3
大同经济文艺广播	国内频道	http://lhttp.qingting.fm/live/20211689/64k.mp3
北京文艺广播	国内频道	https://lhttp.qtfm.cn/live/333/64k.mp3
保定交通频道	国内频道	https://lhttp.qtfm.cn/live/20168/64k.mp3
承德旅游生活广播	国内频道	https://lhttp.qtfm.cn/live/15318158/64k.mp3
北京交通广播	国内频道	https://lhttp.qingting.fm/live/336/64k.mp3
保定新闻频道	国内频道	https://lhttp.qtfm.cn/live/5022440/64k.mp3
大同新闻综合广播	国内频道	http://lhttp.qingting.fm/live/20211690/64k.mp3
北京音乐广播	国内频道	https://lhttp.qtfm.cn/live/332/64k.mp3
怀来人民广播	国内频道	http://lhttp.qingting.fm/live/5022643/64k.mp3
乌海综合广播	国内频道	http://lhttp.qingting.fm/live/15318706/64k.mp3
蒙古之声	国内频道	https://api.xmgspace.me/api/vom-latest/
呼伦贝尔汉语广播	国内频道	https://satellitepull.cnr.cn/live/wx32nmghlbehygb/playlist.m3u8?wsSession=d966c1f28016a758d88ba0c2-174814248595620&wsIPSercert=302e928c9e06924943d63c021170d763
河北交通广播 高清	国内频道	https://satellitepull.cnr.cn/live/wxhebjtgb/playlist.m3u8?wsSession=a919bd0baf31a1a6f3966f08-174814190710731&wsIPSercert=302e928c9e06924943d63c021170d763
呼伦贝尔蒙语广播	国内频道	https://satellitepull.cnr.cn/live/wx32nmghlbemygb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174814238782426&wsIPSercert=302e928c9e06924943d63c021170d763
河北生活广播 高清	国内频道	https://satellitepull.cnr.cn/live/wxhebshgb/playlist.m3u8?wsSession=5047841c34cc76f1a161d1fe-174814204119356&wsIPSercert=302e928c9e06924943d63c021170d763
大连都市之声	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2819/64.m3u8
营口综合广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2861/64.m3u8
营口音乐之声	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2863/64.m3u8
大连体育广播	国内频道	http://lhttp.qingting.fm/live/1085/64k.mp3
幸福956 大连新城乡广播	国内频道	http://ls.qingting.fm/live/1089.m3u8
大连交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/3997/64k.mp3
大连长海之声	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2882/64.m3u8?transcode=ts
盘锦综合广播	国内频道	http://live.xmcdn.com/live/348/64.m3u8
北安综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2767/64.m3u8?transcode=ts
辽宁交通广播	国内频道	https://rscdn.ajmide.com/r_1116/nglive_1116.m3u8
抚顺音乐广播	国内频道	https://rscdn.ajmide.com/r_1801/nglive_1801.m3u8
抚顺经济交通广播	国内频道	https://rscdn.ajmide.com/r_1798/nglive_1798.m3u8
大连少儿广播	国内频道	https://lhttp-hw.qtfm.cn/live/1084/64k.mp3
沈阳新闻综合广播	国内频道	https://rscdn.ajmide.com/r_1288/nglive_1288.m3u8
马鞍山交通音乐广播	国内频道	https://rscdn.ajmide.com/r_2212/nglive_2212.m3u8
长春城市生活广播	国内频道	http://ls.qingting.fm/live/4984.m3u8
马鞍山综合广播	国内频道	https://rscdn.ajmide.com/r_138/nglive_138.m3u8
马鞍山生活故事广播	国内频道	https://rscdn.ajmide.com/r_139/nglive_139.m3u8
海城新闻综合广播	国内频道	http://lhttp.qingting.fm/live/15318107/64k.mp3
辽宁之声	国内频道	https://lhttp.qingting.fm/live/1103/64k.mp3?app_id=web
哈尔滨电视台 新闻综合频道	国内频道	http://stream.hrbtv.net/xwzh/playlist.m3u8
大连新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/1089/64k.mp3
盘锦交通文艺广播	国内频道	http://live.xmcdn.com/live/350/64.m3u8
抚顺综合广播	国内频道	https://rscdn.ajmide.com/r_1800/nglive_1800.m3u8
鲅鱼圈综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2733/64.m3u8?transcode=ts
哈尔滨电视台 娱乐频道	国内频道	http://stream.hrbtv.net/ylpd/playlist.m3u8
哈尔滨电视台 影视频道	国内频道	http://stream.hrbtv.net/yspd/playlist.m3u8
哈尔滨电视台 都市资讯频道	国内频道	http://stream.hrbtv.net/zxpd/playlist.m3u8
辽宁经典音乐广播	国内频道	https://rscdn.ajmide.com/r_1115/nglive_1115.m3u8
抚松广播	国内频道	http://stream7.jlntv.cn/aac_fsgb/sd/live.m3u8
哈尔滨电视台 生活频道	国内频道	http://stream.hrbtv.net/shpd/playlist.m3u8
前郭综合广播	国内频道	http://stream3.jlntv.cn/qggb/playlist.m3u8
伊春第一套广播	国内频道	https://liveplaysr.dbw.cn/lsdream/lYKK5cb/2000/live.m3u8
伊通综合广播	国内频道	http://stream3.jlntv.cn/ytgb/playlist.m3u8
双辽综合广播	国内频道	http://stream3.jlntv.cn/slgb/playlist.m3u8
延吉汉语	国内频道	http://stream7.jlntv.cn/yjgb/playlist.m3u8
伊春第二套广播	国内频道	https://liveplaysr.dbw.cn/lsdream/nktcdk0/2000/live.m3u8
大庆音乐广播	国内频道	https://lhttp.qtfm.cn/live/20500212/64k.mp3
东丰综合广播	国内频道	http://stream3.jlntv.cn/dfgb/playlist.m3u8
大连老友之声广播	国内频道	https://livepull.dlrm.cn/dlrm/0f7ecdf4-629d-458a-ab20-bfdb6618cec3.m3u8?txSecret=f211e4ab812934736a9f6f9f5bc16db120c49ee0a75220fed3db295ea1ca8fa5&txTime=8FAFDD5C
锦州交通广播	国内频道	https://srs.beijihainews.com.cn/video/jtgb/index.m3u8
德惠广播	国内频道	http://stream11.jlntv.cn/aac_dehuigb/sd/live.m3u8
临江县综合广播	国内频道	http://stream9.jlntv.cn/aac_linjianggb/sd/live.m3u8
吉林音乐广播	国内频道	http://stream10.jlntv.cn/fm927/playlist.m3u8
延边汉语新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022488/64k.mp3
锦州经济广播	国内频道	https://srs.beijihainews.com.cn/video/jjgb/index.m3u8
延边旅游广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022438/64k.mp3
锦州新闻广播	国内频道	https://srs.beijihainews.com.cn/video/FM927/index.m3u8
双阳综合广播	国内频道	http://stream11.jlntv.cn/aac_shuangyanggb/sd/live.m3u8
延边交通文艺广播	国内频道	https://srs.iyb983.cn/audio/FM1059/index.m3u8
九台区综合广播	国内频道	http://stream9.jlntv.cn/aac_jiutaigb/sd/live.m3u8
吉林旅游广播	国内频道	https://lhttp.qingting.fm/live/20487/64k.mp3
干安综合广播	国内频道	http://stream7.jlntv.cn/qagb/playlist.m3u8
吉林资讯广播	国内频道	https://live-jlr.jlntv.cn/live/fm1001.m3u8
吉林交通广播	国内频道	https://live-jlr.jlntv.cn/live/fm1038.m3u8
延边朝鲜语新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20324/64k.mp3
吉林新闻综合广播	国内频道	https://live-jlr.jlntv.cn//live/am738.m3u8
哈尔滨综合广播	国内频道	https://stream.hrbtv.net/xwpl/playlist.m3u8
吉林经济广播 老年频率	国内频道	https://live-jlr.jlntv.cn/live/fm953.m3u8
哈尔滨交通广播	国内频道	https://stream.hrbtv.net/jtpl/playlist.m3u8
集安综合广播	国内频道	http://stream3.jlntv.cn/jagb/playlist.m3u8
哈尔滨音乐广播	国内频道	https://stream.hrbtv.net/yypl/playlist.m3u8
哈尔滨文艺广播	国内频道	https://stream.hrbtv.net/wypl/playlist.m3u8
哈尔滨经济广播	国内频道	https://stream.hrbtv.net/876pl/playlist.m3u8
Heart FM冰城102 6	国内频道	https://stream.hrbtv.net/gdpl/playlist.m3u8
吉林健康娱乐广播 老歌听不够 经典永流传	国内频道	https://live-jlr.jlntv.cn/live/fm1019.m3u8
吉林乡村广播	国内频道	https://live-jlr.jlntv.cn/live/fm976.m3u8
延边朝鲜语文艺生活广播	国内频道	https://srs.iybtv.cn/audio/FM1023/index.m3u8
吉林音乐广播 东北亚音乐台	国内频道	https://live-jlr.jlntv.cn/live/fm927.m3u8
大连音乐广播	国内频道	http://lhttp.qingting.fm/live/1084/64k.mp3
沈阳新民广播	国内频道	http://lhttp.qingting.fm/live/5022535/64k.mp3
朝阳县人民广播	国内频道	http://lhttp.qingting.fm/live/20212211/64k.mp3
哈尔滨古典音乐广播	国内频道	http://lhttp.qingting.fm/live/5022338/64k.mp3
牡丹江综合广播	国内频道	https://lhttp.qtfm.cn/live/5022434/64k.mp3
大连普兰店广播	国内频道	https://lhttp-hw.qtfm.cn/live/20212414/64k.mp3
绥中综合广播	国内频道	http://lhttp.qingting.fm/live/20211705/64k.mp3
大连都市之声广播	国内频道	https://lhttp.qtfm.cn/live/1086/64k.mp3
DLR-5 大连音乐广播	国内频道	https://lhttp.qingting.fm/live/1084/64k.mp3
DLR-3 大连体育广播	国内频道	https://lhttp.qingting.fm/live/1085/64k.mp3
大连金普新区 综合广播	国内频道	http://lhttp.qingting.fm/live/15318307/64k.mp3
鸡西综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500089/64k.mp3
辉南综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211566/64k.mp3
长春交通之声	国内频道	http://lhttp.qingting.fm/live/4967/64k.mp3
吉林市交通广播	国内频道	http://lhttp.qingting.fm/live/1819/64k.mp3
哈尔滨冰城融媒体电台	国内频道	https://lhttp-hw.qtfm.cn/live/20212259/64k.mp3
凌源综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318298/64k.mp3
吉林市音乐广播	国内频道	https://lhttp.qtfm.cn/live/20211679/64k.mp3
沈阳新闻广播	国内频道	http://lhttp.qingting.fm/live/20024/64k.mp3
MY FM全国音乐频道 长春少儿与老年生活广播	国内频道	http://lhttp.qingting.fm/live/4984/64k.mp3
公主岭综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20212386/64k.mp3
长春新闻综合广播	国内频道	http://lhttp.qingting.fm/live/5013/64k.mp3
长春经济广播	国内频道	https://lhttp.qtfm.cn/live/4850/64k.mp3
辽宁广播电视台都市广播	国内频道	http://lhttp.qingting.fm/live/1099/64k.mp3
长春经济广播U	国内频道	http://lhttp.qingting.fm/live/4850/64k.mp3
DLR-5 大连少儿广播	国内频道	https://lhttp.qtfm.cn/live/5022506/64k.mp3
辽宁经典流行音乐广播	国内频道	http://lhttp.qingting.fm/live/20021/64k.mp3
牡丹江交通广播	国内频道	https://lhttp.qtfm.cn/live/5022354/64k.mp3
四平综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318197/64k.mp3
榆树综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500231/64k.mp3
京哈高速沿线广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022520/64k.mp3
吉林市广播电视台经济广播	国内频道	http://lhttp.qingting.fm/live/1823/64k.mp3
白山交通广播	国内频道	https://lhttp.qtfm.cn/live/5083/64k.mp3
四平交通文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022465/64k.mp3
辽宁都市广播	国内频道	https://lhttp.qtfm.cn/live/1099/64k.mp3?app
长春少儿与老年生活广播	国内频道	https://lhttp.qtfm.cn/live/4984/64k.mp3
黑龙江生活广播	国内频道	https://lhttp.qtfm.cn/live/4970/64k.mp3
黑龙江新闻广播	国内频道	https://lhttp.qtfm.cn/live/4974/64k.mp3
黑龙江都市	国内频道	https://lhttp-hw.qtfm.cn/live/4968/64k.mp3
梅河口人民广播	国内频道	https://lhttp.qtfm.cn/live/20500115/64k.mp3
黑龙江交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/4973/64k.mp3
大庆综合广播	国内频道	https://lhttp.qtfm.cn/live/20500060/64k.mp3
黑龙江音乐广播	国内频道	https://lhttp.qtfm.cn/live/4969/64k.mp3
黑龙江高校广播	国内频道	https://lhttp-hw.qtfm.cn/live/4976/64k.mp3
延吉交通之声	国内频道	https://lhttp-hw.qtfm.cn/live/15318331/64k.mp3
大庆交通广播	国内频道	https://lhttp.qtfm.cn/live/20500061/64k.mp3
黑龙江朝语广播	国内频道	https://satellitepull.cnr.cn/live/wx32hljcygb/playlist.m3u8?wsSession=a919bd0baf31a1a6f3966f08-174778330216034&wsIPSercert=2683acdad9e689f89519c7ec3f7e218b
安徽交通广播	国内频道	https://lhttp.qtfm.cn/live/1949/64k.mp3
江西信息交通广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/609/64.m3u8
德兴新闻综合广播	国内频道	http://218.64.164.152:5021/live_hls/1/playlist.m3u8
蚌埠交通文艺广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/151/64.m3u8
江西文艺音乐广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/608/64.m3u8
江西综合新闻广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/606/64.m3u8?transcode=ts
云和广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXyunheaud/128k.m3u8
青岛文艺广播	国内频道	http://video10.qtv.com.cn/zhibosjcgb/manifest.m3u8
南京音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/4963/64k.mp3
平湖广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXpinghu4/720p.m3u8
平潭综合广播音乐艺术调频	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2828/64.m3u8
浙江经济广播	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm95/128k.m3u8
兰溪人民广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXlanxiaud/128k.m3u8
上虞广播-2	国内频道	https://l.cztvcloud.com/channels/lantian/SXshangyu2/720p.m3u8
合肥综合广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/148/64.m3u8
灌南综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2722/64.m3u8?transcode=ts
滁州旅游交通广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/174/64.m3u8?transcode=ts
江苏音乐广播	国内频道	http://lzlive.vojs.cn/jAmO6Ng/92/live.m3u8?
南京交通广播	国内频道	http://live.xmcdn.com/live/70/64.m3u8
烟台音乐广播	国内频道	http://live.xmcdn.com/live/2716/64.m3u8
徐州交通广播	国内频道	https://lhttp.qingting.fm/live/4924/64k.mp3
青岛故事广播	国内频道	http://video10.qtv.com.cn/zhibogsgb/manifest.m3u8
徐州音乐广播	国内频道	https://lhttp.qingting.fm/live/4923/64k.mp3
余姚广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXyuyaoaud/128k.m3u8
安徽老年广播	国内频道	http://ls.qingting.fm/live/1951.m3u8
历城广播电视台	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2903/64.m3u8?transcode=ts
温州之声	国内频道	http://lhttp.qingting.fm/live/1155/64k.mp3
浙江城市之声	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm107/128k.m3u8
浙江旅游之声	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm1045/128k.m3u8
江苏交通广播网	国内频道	http://lzlive.vojs.cn/4TaHTeL/92/live.m3u8?
南京体育广播	国内频道	http://live.xmcdn.com/live/88/64.m3u8
扬中人民广播	国内频道	http://live.xmcdn.com/live/2645/64.m3u8
嵊州综合广播	国内频道	https://l.cztvcloud.com/channels/lantian/SXshengzhouaud/128k.m3u8
徐州新闻综合广播	国内频道	https://lhttp.qingting.fm/live/4922/64k.mp3
滁州综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/154/64.m3u8?transcode=ts
文成广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXwenchengaud/128k.m3u8
连云港新农村广播	国内频道	https://rscdn.ajmide.com/r_2482/nglive_2482.m3u8
上海纪实频道 文化中国 广播版	国内频道	https://rscdn.ajmide.com/r_3171/nglive_3171.m3u8
青岛 CGTN Radio	国内频道	https://rscdn.ajmide.com/r_49/nglive_49.m3u8
淮北综合广播	国内频道	https://rscdn.ajmide.com/r_2445/nglive_2445.m3u8
衢州综合广播	国内频道	https://rscdn.ajmide.com/r_1374/nglive_1374.m3u8
厦门综合广播	国内频道	http://lhttp.qingting.fm/live/1737/64k.mp3
浙江交通之声	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm93/128k.m3u8
江苏金陵之声	国内频道	http://lzlive.vojs.cn/Hd2hIgM/92/live.m3u8?
南京经济广播	国内频道	http://live.xmcdn.com/live/69/64.m3u8
浙江新闻频道	国内频道	http://ali-vl.cztv.com/channels/lantian/channel007/360p.m3u8
江苏文艺广播	国内频道	http://lzlive.vojs.cn/pL6NkZo/92/live.m3u8?
丽水龙泉广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXlongquanaud/128k.m3u8
浙江之声	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm88/128k.m3u8
丽水综合广播	国内频道	https://rscdn.ajmide.com/r_2868/nglive_2868.m3u8
浙江民生资讯广播	国内频道	http://ali-m-l.cztv.com/channels/lantian/fm996/128k.m3u8
广德综合广播	国内频道	https://live.gdtv.ah.cn/live/FM893.m3u8
丽水交通音乐广播	国内频道	https://rscdn.ajmide.com/r_2869/nglive_2869.m3u8
厦门音乐广播	国内频道	https://lhttp.qtfm.cn/live/1739/64k.mp3
南昌综合广播	国内频道	https://rscdn.ajmide.com/r_1277/nglive_1277.m3u8
幸福105 徐州农村广播	国内频道	http://stream3.huaihai.tv/aac_gbfm105/playlist.m3u8
连云港交通广播	国内频道	https://rscdn.ajmide.com/r_2481/nglive_2481.m3u8
合肥文旅广播	国内频道	https://lhttp-hw.qtfm.cn/live/1961/64k.mp3
连云港综合广播	国内频道	https://rscdn.ajmide.com/r_2206/nglive_2206.m3u8
Siaoshan FM Radio	国内频道	http://l.cztvcloud.com/channels/lantian/SXxiaoshanaud1/128k.m3u8
开化广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXkaihuaaud/128k.m3u8
江苏新闻广播	国内频道	http://lzlive.vojs.cn/5Fo8mMX/92/live.m3u8?
杭州音乐时尚广播	国内频道	https://live.xmcdn.com/live/1845/64.m3u8
闵行综合广播	国内频道	https://rscdn.ajmide.com/r_1614/nglive_1614.m3u8
青岛	国内频道	http://video10.qtv.com.cn/zhibo875/manifest.m3u8
宿州交通广播	国内频道	https://rscdn.ajmide.com/r_2525/nglive_2525.m3u8
嵊泗广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXshengsiaud/128k.m3u8
绍兴戏曲广播	国内频道	http://lhttp.qingting.fm/live/5054/64k.mp3
萧山综合广播	国内频道	https://l.cztvcloud.com/channels/lantian/SXxiaoshanaud1/128k.m3u8
厦门交通旅游广播	国内频道	https://rscdn.ajmide.com/r_1152/nglive_1152.m3u8
上虞广播-3	国内频道	https://l.cztvcloud.com/channels/lantian/SXshangyuaud/128k.m3u8
江苏经典流行音乐广播	国内频道	https://lhttp.qtfm.cn/live/4938/64k.mp3
江苏财经广播	国内频道	http://lzlive.vojs.cn/caijing/92/live.m3u8?
晋江综合广播	国内频道	https://live.ijjnews.com/jjrd/sd/live.m3u8
宜春新闻综合广播	国内频道	https://liveds-yc.newsyc.com/fmmf/sd/live.m3u8
上虞广播-1	国内频道	https://l.cztvcloud.com/channels/lantian/SXshangyu1/720p.m3u8
德兴之声国际广播 DeXing International	国内频道	http://player4.juyun.tv/camera/158562106.m3u8?
江山市广播电视台广播节目	国内频道	http://play-sh.quklive.com/live/1621846880977914.m3u8
江苏故事广播	国内频道	http://lzlive.vojs.cn/rWjyus9/92/live.m3u8?
如皋人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/20207734/64k.mp3
庆元广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXqingyuanaud/128k.m3u8
上海新闻广播	国内频道	http://lhttp.qingting.fm/live/270/64k.mp3
南京新闻综合广播	国内频道	http://hls.njgb.com/live_hls/1/playlist.m3u8
嘉善新闻综合广播	国内频道	https://p2hs.vzan.com/slowlive/389856315099073802/live.m3u8
台州交通广播	国内频道	https://lhttp.qingting.fm/live/1146/64k.mp3
象山综合广播	国内频道	http://l.cztvcloud.com/channels/lantian/SXxiangshanaud/128k.m3u8
海门新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022640/64k.mp3
上海长三角之声广播	国内频道	https://lhttp-hw.qtfm.cn/live/275/64k.mp3
菏泽音乐广播	国内频道	http://live.hznet.tv:1935/live/live918/32k/tzwj_video.m3u8
舟山交通音乐广播	国内频道	https://lhttp.qingting.fm/live/1161/64k.mp3
温州交通广播	国内频道	http://lhttp.qingting.fm/live/1156/64k.mp3
吴江综合广播	国内频道	https://lhttp.qtfm.cn/live/5022050/64k.mp3
济南新闻综合广播	国内频道	https://lhttp.qtfm.cn/live/1667/64k.mp3
菏泽交通广播	国内频道	http://live.hznet.tv:1935/live/live948/32k/tzwj_video.m3u8
龙游人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318359/64k.mp3
宜春交通音乐广播	国内频道	https://liveds-yc.newsyc.com/fmb/sd/live.m3u8
福州左海之声	国内频道	http://lhttp.qingting.fm/live/3937/64k.mp3
安徽旅游广播	国内频道	https://lhttp.qtfm.cn/live/15318219/64k.mp3
天台人民广播	国内频道	https://lhttp.qingting.fm/live/5022200/64k.mp3
滨州文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/21341/64k.mp3
漳州综合广播	国内频道	http://lhttp.qingting.fm/live/1742/64k.mp3
聊城综合广播	国内频道	https://lhttp.qtfm.cn/live/5022264/64k.mp3
利津县融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500138/64k.mp3
曹县人民广播	国内频道	http://lhttp.qingting.fm/live/5022340/64k.mp3
宝应人民广播	国内频道	http://lhttp.qingting.fm/live/5022457/64k.mp3
湖州综合广播	国内频道	https://lhttp.qingting.fm/live/2810/64k.mp3
上海流行音乐广播 动感101	国内频道	https://lhttp-hw.qtfm.cn/live/274/64k.mp3
靖江广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318120/64k.mp3
聊城经济广播	国内频道	https://lhttp.qtfm.cn/live/5022262/64k.mp3
仙居融媒体广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021908/64k.mp3
盐城综合广播	国内频道	https://lhttp.qtfm.cn/live/20330/64k.mp3
湖州经济广播	国内频道	https://lhttp.qtfm.cn/live/2812/64k.mp3
青岛交通广播	国内频道	http://lhttp.qingting.fm/live/1676/64k.mp3
太和广播电视台	国内频道	https://lhttp-hw.qtfm.cn/live/15318579/64k.mp3
永康电台	国内频道	https://lhttp.qtfm.cn/live/5022570/64k.mp3
山东交通广播	国内频道	http://audiolive302.iqilu.com/sdradioJiaotong/sdradio05/playlist.m3u8
如东综合广播	国内频道	http://lhttp.qingting.fm/live/20579/64k.mp3
桐乡人民广播	国内频道	http://lhttp.qingting.fm/live/5021791/64k.mp3
临沂综合广播	国内频道	https://lhttp.qtfm.cn/live/3992/64k.mp3
宁德综合广播	国内频道	https://live.0593tv.cn/live/grhg5jjxnev6.m3u8
安徽音乐广播	国内频道	https://lhttp.qtfm.cn/live/1947/64k.mp3
九江文化旅游广播	国内频道	https://lhttp.qtfm.cn/live/20212210/64k.mp3
经典105	国内频道	http://audiolive302.iqilu.com/sdradioShenghuo/sdradio04/playlist.m3u8
临沂文艺广播	国内频道	https://lhttp.qtfm.cn/live/3995/64k.mp3
镇江交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/3985/64k.mp3
三门人民广播	国内频道	http://lhttp.qingting.fm/live/15318638/64k.mp3
山东音乐广播	国内频道	http://audiolive302.iqilu.com/sdradioYinyue/sdradio07/playlist.m3u8
南通交通广播	国内频道	https://lhttp.qtfm.cn/live/5021533/64k.mp3
澎湃907 江阴人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/2789/64k.mp3
温州音乐之声	国内频道	https://lhttp.qtfm.cn/live/1149/64k.mp3
滁州南谯之声 经典983电台	国内频道	https://lhttp-hw.qtfm.cn/live/20211575/64k.mp3
青岛经济广播	国内频道	http://lhttp.qingting.fm/live/1674/64k.mp3
杭州交通经济广播	国内频道	https://lhttp.qtfm.cn/live/1133/64k.mp3
厦门经济交通广播	国内频道	http://lhttp.qingting.fm/live/1738/64k.mp3
临沂经济广播	国内频道	https://lhttp.qtfm.cn/live/3994/64k.mp3
寒亭人民广播	国内频道	https://lhttp.qingting.fm/live/4865/64k.mp3
宁德交通旅游广播	国内频道	https://live.0593tv.cn/live/1x71vlpybkk5.m3u8
宿迁新农村广播	国内频道	https://lhttp.qingting.fm/live/21265/64k.mp3
滨州综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021395/64k.mp3
青岛老年广播	国内频道	http://lhttp.qingting.fm/live/4956/64k.mp3
上海浦东新娱乐广播	国内频道	http://lhttp.qingting.fm/live/5022341/64k.mp3
临朐人民广播	国内频道	https://lhttp.qingting.fm/live/20500033/64k.mp3
九江赣北之声广播	国内频道	https://lhttp.qtfm.cn/live/5022648/64k.mp3
福州新闻广播	国内频道	http://lhttp.qingting.fm/live/5025/64k.mp3
平阳电台	国内频道	https://lhttp-hw.qtfm.cn/live/5022624/64k.mp3
即墨人民广播	国内频道	https://lhttp.qingting.fm/live/20807/64k.mp3
淮安综合广播	国内频道	https://lhttp.qtfm.cn/live/4589/64k.mp3
南通综合广播	国内频道	https://lhttp.qtfm.cn/live/21277/64k.mp3
阜宁县融媒体中心 新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20207753/64k.mp3
苏州生活广播	国内频道	http://lhttp.qingting.fm/live/2801/64k.mp3
临沂交通旅游广播	国内频道	https://lhttp.qtfm.cn/live/3993/64k.mp3
常州交通广播	国内频道	https://lhttp.qtfm.cn/live/2796/64k.mp3
青岛胶州广播	国内频道	http://lhttp.qingting.fm/live/20211644/64k.mp3
上海上海动感101	国内频道	https://lhttp.qingting.fm/live/274/64k.mp3
扬州经济音乐广播	国内频道	https://lhttp.qingting.fm/live/2805/64k.mp3
Nice Radio 永安广播电视台综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318388/64k.mp3
嘉兴交通广播	国内频道	http://lhttp.qingting.fm/live/1135/64k.mp3
扬州新闻广播	国内频道	https://lhttp.qingting.fm/live/5000/64k.mp3
嘉兴音乐广播	国内频道	http://lhttp.qingting.fm/live/1136/64k.mp3
临沂音乐科教广播	国内频道	https://lhttp-hw.qtfm.cn/live/4017/64k.mp3
萍乡新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022409/64k.mp3
常熟市融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/2791/64k.mp3
济宁综合广播	国内频道	http://lhttp.qingting.fm/live/4901/64k.mp3
临海人民广播	国内频道	http://lhttp.qingting.fm/live/5022437/64k.mp3
日照交通生活广播 RZBC-2	国内频道	https://lhttp-hw.qtfm.cn/live/4005/64k.mp3
三明综合广播	国内频道	https://lhttp.qtfm.cn/live/5022100/64k.mp3
芜湖交通经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/5027/64k.mp3
苏州新闻广播	国内频道	http://lhttp.qingting.fm/live/2808/64k.mp3
天长综合频率	国内频道	https://lhttp-hw.qtfm.cn/live/4854/64k.mp3
龙岩综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20709/64k.mp3
扬州邗江广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211632/64k.mp3
芜湖音乐故事广播	国内频道	https://lhttp.qtfm.cn/live/5028/64k.mp3
定陶人民广播	国内频道	http://lhttp.qingting.fm/live/20211680/64k.mp3
义安电台	国内频道	https://lhttp.qingting.fm/live/5021979/64k.mp3
威海交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/20671/64k.mp3
安徽小说评书广播	国内频道	https://lhttp.qtfm.cn/live/1951/64k.mp3
苏州戏曲广播	国内频道	http://lhttp.qingting.fm/live/20211622/64k.mp3
慈溪人民广播	国内频道	https://lhttp.qingting.fm/live/5021401/64k.mp3
庆云县融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022403/64k.mp3
滨州交通音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/20519/64k.mp3
东海综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500220/64k.mp3
周村区广播电视台	国内频道	https://lhttp-hw.qtfm.cn/live/20500132/64k.mp3
北仑电台	国内频道	https://lhttp.qingting.fm/live/1153/64k.mp3
苏州儿童广播	国内频道	http://lhttp.qingting.fm/live/2807/64k.mp3
威海综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20669/64k.mp3
衢州新闻广播	国内频道	http://lhttp.qingting.fm/live/20444/64k.mp3
嘉兴综合广播 FN104 1	国内频道	https://lhttp-hw.qtfm.cn/live/1154/64k.mp3
龙泉驿区龙泉人民广播	国内频道	https://lhttp.qingting.fm/live/20207769/64k.mp3?app_id=web
南昌交通音乐广播	国内频道	https://lhttp.qtfm.cn/live/1804/64k.mp3
安庆农村广播	国内频道	https://lhttp.qingting.fm/live/1966/64k.mp3
大丰人民广播	国内频道	https://lhttp.qingting.fm/live/20211708/64k.mp3
江西广播电视台新闻广播	国内频道	http://lhttp.qingting.fm/live/1809/64k.mp3
宿迁交通广播	国内频道	https://lhttp.qingting.fm/live/5004/64k.mp3
济南都市广播	国内频道	https://lhttp.qtfm.cn/live/5022333/64k.mp3
杭州城市资讯广播杭州潮流音乐电台	国内频道	https://lhttp-hw.qtfm.cn/live/15318146/64k.mp3
淄博综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/1678/64k.mp3
苏州都市音乐广播	国内频道	http://lhttp.qingting.fm/live/2803/64k.mp3
成武综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211637/64k.mp3
嘉兴对农广播	国内频道	https://lhttp-hw.qtfm.cn/live/1136/64k.mp3
泉州刺桐之声	国内频道	https://lhttp.qingting.fm/live/5022360/64k.mp3
宣城交通文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/5023/64k.mp3
无锡梁溪之声	国内频道	http://lhttp.qingting.fm/live/2782/64k.mp3
上海经典金曲广播	国内频道	https://lhttp-hw.qtfm.cn/live/273/64k.mp3
杭州华语之声网络广播	国内频道	https://lhttp.qtfm.cn/live/20505/64k.mp3
南通生活广播	国内频道	https://lhttp.qtfm.cn/live/21275/64k.mp3
福建新闻综合广播	国内频道	https://lhttp.qtfm.cn/live/1731/64k.mp3
宿州文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022400/64k.mp3
金山人民广播	国内频道	https://lhttp.qingting.fm/live/4022/64k.mp3
东营生活广播	国内频道	http://lhttp.qingting.fm/live/20211580/64k.mp3
烟台汽车音乐广播	国内频道	http://lhttp.qingting.fm/live/5022382/64k.mp3
常熟市融媒体中心综合广播 声动1008	国内频道	https://lhttp-hw.qtfm.cn/live/2792/64k.mp3
安丘924	国内频道	http://lhttp.qingting.fm/live/20212216/64k.mp3
抚州新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500226/64k.mp3
寿光广播电视台	国内频道	https://lhttp.qtfm.cn/live/20500211/64k.mp3
杭州市广播电视台西湖之声	国内频道	https://lhttp.qtfm.cn/live/1163/64k.mp3
苏州交通经济广播	国内频道	http://lhttp.qingting.fm/live/2806/64k.mp3
濉溪综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500240/64k.mp3
南康广播	国内频道	https://lhttp.qtfm.cn/live/5021869/64k.mp3
昆山人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500128/64k.mp3
威海音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318612/64k.mp3
嘉兴新闻广播	国内频道	http://lhttp.qingting.fm/live/1154/64k.mp3
临淄广播	国内频道	https://lhttp-hw.qtfm.cn/live/20212204/64k.mp3
上海经典音乐广播	国内频道	http://lhttp.qingting.fm/live/267/64k.mp3
宿豫人民广播	国内频道	https://lhttp.qingting.fm/live/5005/64k.mp3
福建交通广播	国内频道	https://lhttp.qtfm.cn/live/1733/64k.mp3
宁海新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022406/64k.mp3
城阳综合广播 青岛广播爱车940	国内频道	https://lhttp-hw.qtfm.cn/live/5022537/64k.mp3
福建经济广播	国内频道	https://lhttp.qtfm.cn/live/1732/64k.mp3
历城区融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500194/64k.mp3
上海浦东东上海之声	国内频道	http://lhttp.qingting.fm/live/21355/64k.mp3
东阳综合广播	国内频道	https://lhttp.qtfm.cn/live/21181/64k.mp3
济南文艺广播	国内频道	http://lhttp.qingting.fm/live/1670/64k.mp3
温州综合广播	国内频道	https://lhttp.qtfm.cn/live/1155/64k.mp3
南安市广播电视台综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021731/64k.mp3
安溪茶频率	国内频道	https://lhttp.qtfm.cn/live/5022135/64k.mp3
合肥故事广播	国内频道	http://lhttp.qingting.fm/live/1961/64k.mp3
太仓综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20207759/64k.mp3
乐清人民广播	国内频道	http://lhttp.qingting.fm/live/20204/64k.mp3
南平综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022065/64k.mp3
山东综合广播	国内频道	https://lhttp.qtfm.cn/live/20234/64k.mp3
诸暨人民广播	国内频道	http://lhttp.qingting.fm/live/5022482/64k.mp3
扬州江都广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022636/64k.mp3
山东维语都市广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211680/64k.mp3
台州音乐广播	国内频道	https://lhttp.qingting.fm/live/1144/64k.mp3
山东文艺广播	国内频道	https://lhttp.qtfm.cn/live/20238/64k.mp3
枣庄交通	国内频道	https://lhttp.qtfm.cn/live/1688/64k.mp3
宁波交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/1140/64k.mp3
仪征人民广播	国内频道	https://lhttp.qingting.fm/live/15318182/64k.mp3
台州综合广播	国内频道	https://lhttp.qingting.fm/live/1145/64k.mp3
宁波经济广播	国内频道	https://lhttp.qtfm.cn/live/1152/64k.mp3
南通经济广播	国内频道	https://lhttp.qtfm.cn/live/21327/64k.mp3
云霄综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500106/64k.mp3
尤溪综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022498/64k.mp3
嘉兴交通经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/1135/64k.mp3
阜阳经济广播	国内频道	https://lhttp.qtfm.cn/live/5022571/64k.mp3
合肥文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/1975/64k.mp3
常州音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/2799/64k.mp3
安徽农村广播	国内频道	https://lhttp.qtfm.cn/live/1950/64k.mp3
安徽经济广播	国内频道	https://lhttp.qtfm.cn/live/4916/64k.mp3
新余经济交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/20093/64k.mp3
宁波综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/1138/64k.mp3
东营综合广播	国内频道	http://lhttp.qingting.fm/live/20144/64k.mp3
宁波音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/1142/64k.mp3
山东经济广播	国内频道	https://lhttp.qtfm.cn/live/20236/64k.mp3
上海交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/266/64k.mp3
江西故事广播	国内频道	https://lhttp.qtfm.cn/live/20500092/64k.mp3
济南音乐广播	国内频道	https://lhttp.qtfm.cn/live/1671/64k.mp3
上海东广新闻资讯广播	国内频道	http://lhttp.qingting.fm/live/275/64k.mp3
潍坊新闻广播	国内频道	https://lhttp.qtfm.cn/live/20320/64k.mp3
宜兴交通广播	国内频道	http://lhttp.qingting.fm/live/3982/64k.mp3
宿州综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022399/64k.mp3
枣庄综合广播	国内频道	https://lhttp.qtfm.cn/live/1686/64k.mp3
上海音乐广播	国内频道	http://lhttp.qingting.fm/live/273/64k.mp3
福州交通之声	国内频道	http://lhttp.qingting.fm/live/5026/64k.mp3
安徽综合广播	国内频道	https://lhttp.qtfm.cn/live/4919/64k.mp3
上海第一财经广播	国内频道	https://lhttp-hw.qtfm.cn/live/276/64k.mp3
丹阳市融媒体中心综合广播 丹阳之声	国内频道	https://lhttp-hw.qtfm.cn/live/20207749/64k.mp3
舟山新闻综合广播	国内频道	https://lhttp.qingting.fm/live/1160/64k.mp3
常州经济广播	国内频道	https://lhttp.qtfm.cn/live/2794/64k.mp3
无锡音乐广播	国内频道	http://lhttp.qingting.fm/live/2779/64k.mp3
张家港综合广播	国内频道	https://lhttp.qtfm.cn/live/5021877/64k.mp3
东营交通音乐广播	国内频道	http://lhttp.qingting.fm/live/20142/64k.mp3
上海戏剧曲艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/269/64k.mp3
常州新闻综合广播	国内频道	https://lhttp.qtfm.cn/live/2798/64k.mp3
安徽戏曲广播	国内频道	https://lhttp.qtfm.cn/live/1952/64k.mp3
济南故事广播	国内频道	https://lhttp.qtfm.cn/live/1672/64k.mp3
济南交通广播	国内频道	https://lhttp.qingting.fm/live/1669/64k.mp3
合肥交通信息广播	国内频道	https://lhttp-hw.qtfm.cn/live/1960/64k.mp3
安庆综合广播	国内频道	https://lhttp.qingting.fm/live/1965/64k.mp3
浦东综合广播 东上海之声	国内频道	https://lhttp-hw.qtfm.cn/live/21355/64k.mp3
扬州交通广播	国内频道	https://lhttp.qingting.fm/live/2804/64k.mp3
九江交通广播	国内频道	https://lhttp.qingting.fm/live/5021918/64k.mp3
抚州交通音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500015/64k.mp3
徐州农村广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211623/64k.mp3
上海丽都广播电台 1940 s Shanghai Vintage Jazz Shidaiqu Radio	国内频道	https://radio.nitro-server.uk/listen/1940sshanghaioldtimesmusicradio/radio.mp3
安徽生活广播	国内频道	http://lhttp.qingting.fm/live/1948/64k.mp3
临安综合广播	国内频道	https://lhttp.qtfm.cn/live/20005/64k.mp3
浙江之声中波	国内频道	http://satellitepull.cnr.cn/live/wxzjzs/playlist.m3u8?wsSession=1c983a4091d3a5f8a963629b-174704991695690&wsIPSercert=cfb15583bad3e1e7c083a9a0d492bf48
安徽音乐广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahyygb/playlist.m3u8?wsSession=a919bd0baf31a1a6f3966f08-174830359776346&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽经济广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahjjgb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174830209736930&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽农村广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahncgb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174830334758393&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽综合广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahxxgb/playlist.m3u8?wsSession=a919bd0baf31a1a6f3966f08-174830198864311&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽交通广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahjtgb/playlist.m3u8?wsSession=d966c1f28016a758d88ba0c2-174830326162340&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽生活广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahshgb/playlist.m3u8?wsSession=5047841c34cc76f1a161d1fe-174830227253764&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽旅游广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahlygb/playlist.m3u8?wsSession=d966c1f28016a758d88ba0c2-174830268515298&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽老年广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahxspsgb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174830349218686&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
安徽戏曲广播 高清	国内频道	http://satellitepull.cnr.cn/live/wxahxqgb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174830342984889&wsIPSercert=cd39a342afce39d82188ebae3a31d1b8
应城综合广播	国内频道	http://live.xmcdn.com/live/2798/64.m3u8
禹州人民广播电台 调频	国内频道	http://live.ximalaya.com/radio-first-page-app/live/2866/24.m3u8
襄阳综合广播	国内频道	http://ls.qingting.fm/live/1307.m3u8
襄阳交通音乐广播	国内频道	http://ls.qingting.fm/live/1308.m3u8
武汉交通广播	国内频道	http://ls.qingting.fm/live/4665.m3u8
衡阳县综合广播汽车音乐电台	国内频道	https://live.ximalaya.com/radio-first-page-app/live/1182/64.m3u8?transcode=ts
吉首综合广播飞扬101	国内频道	https://liveplay-srs.voc.com.cn/hls/broadcast/143_a544b7.m3u8
武汉经典音乐广播	国内频道	http://ls.qingting.fm/live/1297.m3u8
宜昌音乐生活广播	国内频道	https://liveplay.ycrmt.cn/fm/qct.m3u8
河南卷卷猫电台	国内频道	http://lhttp.qingting.fm/live/20500038/64k.mp3
龙山综合广播龙凤之声	国内频道	https://liveplay-srs.voc.com.cn/hls/broadcast/146_80a15b.m3u8
郑州人民广播电台 新闻广播	国内频道	http://lhttp.qingting.fm/live/1220/64k.mp3
河南网络广播	国内频道	http://stream3.hndt.com/now/SXJtR4M4/playlist.m3u8
河南新闻广播	国内频道	https://stream.hndt.com/live/xinwen/playlist.m3u8
河南网络格莱美音乐台 Grammy Radio	国内频道	http://stream3.hndt.com/now/yorSd1X2/playlist.m3u8
河南交通广播	国内频道	https://stream.hndt.com/live/jiaotong/playlist.m3u8
河南音乐广播	国内频道	https://stream.hndt.com/live/yinyue/playlist.m3u8
河南教育广播	国内频道	https://stream.hndt.com/live/jiaoyu/playlist.m3u8
河南信息广播	国内频道	https://stream.hndt.com/live/leling/playlist.m3u8
河南影视广播	国内频道	https://stream.hndt.com/live/yingshi/playlist.m3u8
河南警广之声	国内频道	http://stream3.hndt.com/now/prIgXGFo/playlist.m3u8
湖南音乐之声	国内频道	http://a.live.hnradio.com/yypd/radio120k_yypd.m3u8?auth_key=1588751172-0-0-d97b858279c1c86650172b9913ea4af2
河南网络经典FM	国内频道	http://stream3.hndt.com/now/C5NvUpwy/playlist.m3u8
河南戏曲广播	国内频道	https://stream.hndt.com/live/yule/playlist.m3u8
宜昌新闻综合广播	国内频道	https://lhttp.qingting.fm/live/20565/64k.mp3
宜昌交通广播	国内频道	https://lhttp.qingting.fm/live/20563/64k.mp3
郑州人民广播电台 音乐广播	国内频道	http://lhttp.qingting.fm/live/4921/64k.mp3
林州人民广播	国内频道	http://lhttp.qingting.fm/live/20211604/64k.mp3
洛阳音乐广播	国内频道	http://lhttp.qingting.fm/live/1226/64k.mp3
长沙交通广播	国内频道	http://lhttp.qingting.fm/live/3967/64k.mp3
光山人民广播	国内频道	http://lhttp.qingting.fm/live/20500029/64k.mp3
怀化交通文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022070/64k.mp3
洛阳交通广播	国内频道	http://lhttp.qingting.fm/live/1227/64k.mp3
孝感交通音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022063/64k.mp3
岳阳县综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500129/64k.mp3
宛城都市音乐广播	国内频道	https://lhttp.qingting.fm/live/5022725/64k.mp3
澧县人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318178/64k.mp3
武汉经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/20200/64k.mp3
黄石经济广播	国内频道	https://lhttp.qingting.fm/live/3964/64k.mp3
郑州人民广播电台 交通广播	国内频道	http://lhttp.qingting.fm/live/1211/64k.mp3
平顶山交通广播	国内频道	https://lhttp.qtfm.cn/live/5022421/64k.mp3
安阳交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/2138/64k.mp3
濮阳交通广播	国内频道	https://lhttp.qtfm.cn/live/1233/64k.mp3
监利电台Jianli National Radio	国内频道	https://lhttp.qtfm.cn/live/15318507/64k.mp3
安阳音乐生活广播	国内频道	https://lhttp-hw.qtfm.cn/live/2123/64k.mp3
长沙音乐广播	国内频道	https://lhttp.qtfm.cn/live/20847/64k.mp3
郑州人民广播电台 经济广播	国内频道	http://lhttp.qingting.fm/live/1221/64k.mp3
黄冈交通音乐广播	国内频道	https://lhttp.qingting.fm/live/20207776/64k.mp3
平顶山综合广播	国内频道	https://lhttp.qtfm.cn/live/5022420/64k.mp3
岳阳综合广播	国内频道	http://lhttp.qingting.fm/live/20989/64k.mp3
怀化综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022069/64k.mp3
宜章综合广播	国内频道	https://lhttp.qtfm.cn/live/15318691/64k.mp3
仙桃综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211562/64k.mp3
邵阳经济广播	国内频道	http://lhttp.qingting.fm/live/20500058/64k.mp3
郑州经典音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/1223/64k.mp3
湖南音乐之声广播 芒果音乐台	国内频道	https://lhttp-hw.qtfm.cn/live/4979/64k.mp3
岳阳交通广播	国内频道	http://lhttp.qingting.fm/live/20987/64k.mp3
濮阳综合广播	国内频道	https://lhttp.qingting.fm/live/20207739/64k.mp3
南阳交通音乐广播	国内频道	https://lhttp.qingting.fm/live/1212/64k.mp3
咸宁综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5067/64k.mp3
岳阳时尚广播EASY FM	国内频道	http://lhttp.qingting.fm/live/5022391/64k.mp3
三门峡交通文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318227/64k.mp3
娄底交通广播	国内频道	https://lhttp.qingting.fm/live/20507/64k.mp3
安阳综合新闻广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318224/64k.mp3
开封交通广播	国内频道	http://lhttp.qingting.fm/live/1214/64k.mp3
开封综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022653/64k.mp3
巩义综合广播	国内频道	https://lhttp.qingting.fm/live/5022551/64k.mp3
郴州综合广播	国内频道	https://lhttp.qingting.fm/live/20489/64k.mp3
偃师综合广播	国内频道	https://lhttp.qingting.fm/live/20211321/64k.mp3
周口综合广播	国内频道	https://lhttp.qtfm.cn/live/20212215/64k.mp3
孝感综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022064/64k.mp3
孝昌964电台	国内频道	https://lhttp-hw.qtfm.cn/live/15318546/64k.mp3
襄阳文化教育广播	国内频道	http://lhttp.qingting.fm/live/5057/64k.mp3
天门综合广播	国内频道	https://lhttp.qtfm.cn/live/20500199/64k.mp3
周口交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318700/64k.mp3
宜昌都市生活广播	国内频道	https://lhttp.qingting.fm/live/20567/64k.mp3
武汉新闻广播	国内频道	http://lhttp.qingting.fm/live/20198/64k.mp3
长沙品味音乐广播	国内频道	http://lhttp.qingting.fm/live/4930/64k.mp3
应城市融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500227/64k.mp3
常德综合广播	国内频道	https://lhttp.qingting.fm/live/15318208/64k.mp3
益阳综合广播	国内频道	https://lhttp.qingting.fm/live/20314/64k.mp3
鼎城人民广播	国内频道	https://lhttp.qingting.fm/live/5021860/64k.mp3
郑州人民广播电台 文化娱乐广播	国内频道	http://lhttp.qingting.fm/live/1222/64k.mp3
咸宁交通音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/5068/64k.mp3
常德交通广播	国内频道	https://lhttp.qingting.fm/live/15318209/64k.mp3
娄底综合广播	国内频道	https://lhttp.qtfm.cn/live/21213/64k.mp3
湖北经典音乐广播	国内频道	https://lhttp.qtfm.cn/live/1296/64k.mp3
河南星河音乐广播	国内频道	http://lhttp.qingting.fm/live/20210755/64k.mp3
十堰综合广播	国内频道	http://lhttp.qingting.fm/live/20338/64k.mp3
郑州音乐广播	国内频道	https://lhttp.qtfm.cn/live/4921/64k.mp3
十堰交通音乐广播	国内频道	https://lhttp.qingting.fm/live/20342/64k.mp3
开封音乐广播	国内频道	http://lhttp.qingting.fm/live/4569/64k.mp3
湘潭新闻综合广播 私家车音乐广播	国内频道	https://lhttp.qingting.fm/live/15318549/64k.mp3
恩施交通音乐广播	国内频道	https://lhttp.qtfm.cn/live/5022719/64k.mp3
商丘交通广播	国内频道	https://lhttp.qingting.fm/live/5021932/64k.mp3
商丘综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022443/64k.mp3
郑州交通广播	国内频道	https://lhttp.qtfm.cn/live/1211/64k.mp3
兰考综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500167/64k.mp3
恩施综合广播	国内频道	https://lhttp.qingting.fm/live/5022718/64k.mp3
公安县综合广播	国内频道	https://lhttp.qtfm.cn/live/5063/64k.mp3
湖北之声	国内频道	https://lhttp.qingting.fm/live/1303/64k.mp3
郑州文体旅游广播	国内频道	https://lhttp.qtfm.cn/live/1222/64k.mp3
郑州新闻综合广播	国内频道	https://lhttp.qtfm.cn/live/1220/64k.mp3
江陵广播电视台 综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500203/64k.mp3
岳阳经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022391/64k.mp3
团风县广播电视台	国内频道	https://lhttp.qtfm.cn/live/20500189/64k.mp3
湖北之声中波	国内频道	http://satellitepull.cnr.cn/live/wx32hubzsgb/playlist.m3u8?wsSession=d8b4488aebb72eb396f72a83-174705023278003&wsIPSercert=cfb15583bad3e1e7c083a9a0d492bf48
长垣广播电视台综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318663/64k.mp3
南宁故事广播	国内频道	https://hls.nntv.cn/nnradio/895_24.m3u8
佛山南海广播	国内频道	https://radiopull.radiofoshan.com.cn/live/1400820947_BSID_42_audio.m3u8
广州青少年广播	国内频道	http://live.xmcdn.com/live/259/64.m3u8
鹤山人民广播	国内频道	http://ls.qingting.fm/live/1286.m3u8
潮州戏曲广播	国内频道	https://lhttp.qingting.fm/live/4595/64k.mp3
博罗综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2848/64.m3u8?transcode=ts
江门新会电台	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2916/64.m3u8?transcode=ts
广西文艺广播	国内频道	https://stream.bbrtv.com:10443/hls/rCjJ4Y1MR/rCjJ4Y1MR_live.m3u8
肇庆综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2892/64.m3u8?transcode=ts
百色音乐广播	国内频道	https://vod.bsyjrb.cn/live/82c95bdd98f2.m3u8
佛山综合广播	国内频道	https://radiopull.radiofoshan.com.cn/live/1400820947_BSID_46_audio.m3u8
广东珠江之声	国内频道	http://ls.qingting.fm/live/470.m3u8
广西旅游广播	国内频道	http://ls.qingting.fm/live/1753.m3u8
广西综合广播	国内频道	https://stream.bbrtv.com:10443/hls/sIoyCf1Gg/sIoyCf1Gg_live.m3u8
佛山顺德广播	国内频道	https://radiopull.radiofoshan.com.cn/live/1400820947_BSID_44_audio.m3u8
北部湾之声	国内频道	https://stream.bbrtv.com:10443/hls/_6ax4Y1MR/_6ax4Y1MR_live.m3u8
肇庆高要综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2870/64.m3u8?transcode=ts
深圳宝安湾区之声	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2912/64.m3u8?transcode=ts
广西交通广播	国内频道	https://lhttp-hw.qtfm.cn/live/1758/64k.mp3
CRI南海之声	国内频道	http://sk.cri.cn/nhzs.m3u8
广西经济广播	国内频道	https://stream.bbrtv.com:10443/hls/wrr24LJGR/wrr24LJGR_live.m3u8
钦州音乐广播	国内频道	https://stream.gxqzxw.com/aac_audio889/playlist.m3u8
佛山电台真爱946	国内频道	https://radiopull.radiofoshan.com.cn/live/1400389414_BSID_42_audio.m3u8
增城人民广播	国内频道	http://lhttp.qingting.fm/live/20211702/64k.mp3
广西教育广播	国内频道	https://stream.bbrtv.com:10443/hls/I7LJVL1Gg/I7LJVL1Gg_live.m3u8
国际旅游岛之声	国内频道	http://ls.qingting.fm/live/1862.m3u8
广东城市之声	国内频道	https://lhttp.qtfm.cn/live/469/64k.mp3
三亚天涯之声	国内频道	http://lhttp.qingting.fm/live/20450/64k.mp3
贵港综合广播 贵港金曲1019	国内频道	https://lhttp-hw.qtfm.cn/live/20697/64k.mp3
深圳私家车广播	国内频道	https://lhttp.qtfm.cn/live/1273/64k.mp3
深圳飞扬971	国内频道	https://lhttp.qtfm.cn/live/1271/64k.mp3
云浮综合广播	国内频道	http://lhttp.qingting.fm/live/5022442/64k.mp3
佛冈电台	国内频道	https://lhttp-hw.qtfm.cn/live/15318379/64k.mp3
化州融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318689/64k.mp3
顺德音乐之声	国内频道	https://lhttp.qtfm.cn/live/20500150/64k.mp3
广州汽车音乐电台金曲音乐广播	国内频道	http://lhttp.qingting.fm/live/20192/64k.mp3
广东音乐之声	国内频道	https://lhttp.qtfm.cn/live/1260/64k.mp3
三亚旅游之声103 8	国内频道	http://lhttp.qingting.fm/live/15318203/64k.mp3
梅县客都之声	国内频道	https://lhttp.qtfm.cn/live/5021942/64k.mp3
花都人民广播	国内频道	https://lhttp.qingting.fm/live/1263/64k.mp3
恩平人民广播	国内频道	https://lhttp.qingting.fm/live/20701/64k.mp3
开平电台 飞扬956	国内频道	https://lhttp-hw.qtfm.cn/live/5037/64k.mp3
茂名综合广播	国内频道	http://lhttp.qingting.fm/live/20500088/64k.mp3
海南交通广播	国内频道	http://lhttp.qingting.fm/live/5022079/64k.mp3
广西文艺广播广西音乐台	国内频道	https://lhttp-hw.qtfm.cn/live/4875/64k.mp3
南宁交通音乐广播	国内频道	https://lhttp.qtfm.cn/live/20767/64k.mp3
广东新闻广播	国内频道	https://lhttp.qtfm.cn/live/1254/64k.mp3
阳江综合广播	国内频道	https://lhttp.qtfm.cn/live/15318429/64k.mp3
潮州交通音乐广播	国内频道	https://lhttp.qingting.fm/live/4594/64k.mp3
珠海交通875	国内频道	http://lhttp.qingting.fm/live/1275/64k.mp3
广西经济广播 970女主播电台	国内频道	https://lhttp-hw.qtfm.cn/live/1754/64k.mp3
MY FM全国音乐频道	国内频道	http://lhttp.qingting.fm/live/20194/64k.mp3
深圳交通广播	国内频道	https://lhttp.qtfm.cn/live/1286/64k.mp3
清远综合广播	国内频道	http://lhttp.qingting.fm/live/15318668/64k.mp3
南宁综合广播	国内频道	https://lhttp.qtfm.cn/live/20358/64k.mp3
海口交通广播	国内频道	http://lhttp.qingting.fm/live/5022079/64k.mp3?
广东交通之声	国内频道	https://lhttp.qtfm.cn/live/1262/64k.mp3
广州市番禺区广播	国内频道	https://lhttp.qtfm.cn/live/20212427/64k.mp3
广州新闻资讯广播台	国内频道	http://lhttp.qingting.fm/live/4848/64k.mp3
湛江廉江广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211578/64k.mp3
广东南粤之声	国内频道	https://lhttp.qtfm.cn/live/470/64k.mp3
英德综合广播	国内频道	https://lhttp.qtfm.cn/live/5022392/64k.mp3
深圳龙岗频道	国内频道	http://lhttp.qingting.fm/live/20160/64k.mp3
海口音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/20010/64k.mp3
广州经济交通广播	国内频道	http://lhttp.qingting.fm/live/4955/64k.mp3
台山五邑旅游频道	国内频道	https://lhttp.qingting.fm/live/5022062/64k.mp3
湾区音乐台 鹤山音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500163/64k.mp3
海南音乐广播	国内频道	http://lhttp.qingting.fm/live/4878/64k.mp3
南方生活广播	国内频道	https://lhttp.qtfm.cn/live/468/64k.mp3
潮州综合广播	国内频道	https://lhttp.qingting.fm/live/4596/64k.mp3
广东文体广播	国内频道	https://lhttp.qtfm.cn/live/471/64k.mp3
海南新闻广播	国内频道	http://lhttp.qingting.fm/live/1861/64k.mp3
广东股市广播	国内频道	https://lhttp.qtfm.cn/live/4847/64k.mp3
海口综合广播	国内频道	https://lhttp.qtfm.cn/live/5022015/64k.mp3
海南旅游广播	国内频道	https://lhttp.qtfm.cn/live/1862/64k.mp3
广西教育广播 私家车930	国内频道	https://lhttp-hw.qtfm.cn/live/1756/64k.mp3
惠州综合广播	国内频道	https://lhttp.qtfm.cn/live/5016/64k.mp3
万宁综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500237/64k.mp3
北部湾之声 The Voice of Beibu Gulf	国内频道	https://lhttp-hw.qtfm.cn/live/1757/64k.mp3
广西综合广播 新闻910	国内频道	https://lhttp-hw.qtfm.cn/live/1753/64k.mp3
北海广播电视台新闻综合广播	国内频道	https://lhttp.qtfm.cn/live/20861/64k.mp3
海南国际旅游岛之声	国内频道	http://lhttp.qingting.fm/live/1862/64k.mp3
北海交通音乐广播 BTR	国内频道	https://lhttp.qtfm.cn/live/20211621/64k.mp3
东源电台	国内频道	https://lhttp-hw.qtfm.cn/live/20500124/64k.mp3
兴宁电台	国内频道	https://lhttp-hw.qtfm.cn/live/20500218/64k.mp3
CRI HIT FM 广州	国内频道	http://satellitepull.cnr.cn/live/wxhitfm/playlist.m3u8?wsSession=5047841c34cc76f1a161d1fe-174718013932472&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
重庆之声	国内频道	http://ls.qingting.fm/live/1498.m3u8
乐至综合广播	国内频道	http://175.155.106.72:89/live6/live6.m3u8
重庆交通广播	国内频道	http://ls.qingting.fm/live/1500.m3u8
金川乡村频道	国内频道	http://live.jinchuanrmt.com:90/live/jcxc.m3u8
彭州综合广播	国内频道	http://live.xmcdn.com/live/2781/64.m3u8
重庆私家车广播	国内频道	http://ls.qingting.fm/live/1502.m3u8
内江综合广播	国内频道	https://www.scnj.tv/hls_njtv/live/zhgb.m3u8
内江交通广播	国内频道	https://www.scnj.tv/hls_njtv/live/jtgb.m3u8
雅安广播电视台综合广播	国内频道	http://iovliveplay.radio.cn/fm/1600000003331h.m3u8
开州综合广播	国内频道	http://183.64.174.171:10124/tlgb.m3u8
重庆音乐广播	国内频道	http://ls.qingting.fm/live/647.m3u8
雅安交通旅游广播	国内频道	https://play.yunxya.com/audiolive/whsh.m3u8
大竹综合广播	国内频道	https://lmt.dazhutv.cn/live3/live3.m3u8
广安交通旅游广播	国内频道	https://live1.gatv.com.cn:90/live/LYJT.m3u8
广安综合广播	国内频道	https://live1.gatv.com.cn:90/live/xwgb.m3u8
楚雄综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/4030/64k.mp3
云南新闻广播	国内频道	https://lhttp.qtfm.cn/live/1926/64k.mp3
那曲综合广播	国内频道	https://pili-live-hls-zdzz-tv.zzxwcm.cn/zdzz-tv/nqzhgb.m3u8
雅安综合广播	国内频道	https://play.yunxya.com/audiolive/1047.m3u8
郫都综合广播亚洲音乐965	国内频道	http://asiafm.vip:8000/fm965
云南交通之声	国内频道	https://lhttp-hw.qtfm.cn/live/1928/64k.mp3
云南音乐广播	国内频道	https://lhttp.qtfm.cn/live/1929/64k.mp3
云南经济广播	国内频道	https://lhttp.qtfm.cn/live/1927/64k.mp3
云南民族广播	国内频道	https://lhttp.qtfm.cn/live/1933/64k.mp3
昆明城市管理广播	国内频道	https://lhttp.qtfm.cn/live/1936/64k.mp3
万盛融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318480/64k.mp3
大理综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20207747/64k.mp3
巴南综合广播	国内频道	https://lhttp.qtfm.cn/live/5022385/64k.mp3
云南国际广播 Yunnan International Radio	国内频道	https://gbw.ynradio.cn/radio/gjgb.stream/playlist.m3u8
红河综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/4033/64k.mp3
泸州综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021557/64k.mp3
六盘水综合广播	国内频道	https://lhttp.qingting.fm/live/20211616/64k.mp3
巴中综合广播	国内频道	https://lhttp.qtfm.cn/live/20210239/64k.mp3
贵州交通广播	国内频道	http://lhttp.qingting.fm/live/20057/64k.mp3
双流人民广播	国内频道	https://lhttp.qingting.fm/live/20211587/64k.mp3
习水综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318201/64k.mp3
成都文化休闲广播	国内频道	https://lhttp-hw.qtfm.cn/live/4892/64k.mp3
崇州人民广播	国内频道	http://lhttp.qingting.fm/live/20500066/64k.mp3
泸州交通音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021559/64k.mp3
泸州对农经济生活广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021565/64k.mp3
怒江综合广播	国内频道	https://lhttp.qtfm.cn/live/15318176/64k.mp3
成都交通文艺广播	国内频道	https://lhttp-hw.qtfm.cn/live/4891/64k.mp3
弥勒人民广播	国内频道	https://lhttp.qingting.fm/live/5022531/64k.mp3
乐山综合广播	国内频道	https://lhttp.qtfm.cn/live/1122/64k.mp3
乐山音乐交通广播	国内频道	https://lhttp.qtfm.cn/live/4864/64k.mp3
叙州综合广播 汽车音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500137/64k.mp3
四川交通广播	国内频道	https://lhttp.qtfm.cn/live/4886/64k.mp3
成都经济广播	国内频道	https://lhttp-hw.qtfm.cn/live/1121/64k.mp3
巴中交通旅游广播	国内频道	https://lhttp.qtfm.cn/live/20209340/64k.mp3
大理市电台苍洱调频	国内频道	https://lhttp-hw.qtfm.cn/live/1940/64k.mp3
开远人民广播	国内频道	https://lhttp.qingting.fm/live/5022383/64k.mp3
兴仁广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500077/64k.mp3
四川新闻广播	国内频道	https://lhttp.qtfm.cn/live/4906/64k.mp3
广汉人民广播	国内频道	https://lhttp.qingting.fm/live/20212405/64k.mp3
威宁综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022342/64k.mp3
七星关人民广播	国内频道	https://lhttp.qingting.fm/live/5021866/64k.mp3
四川民族广播	国内频道	https://lhttp.qtfm.cn/live/1115/64k.mp3
三台人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318544/64k.mp3
达州综合广播	国内频道	https://lhttp.qtfm.cn/live/5022394/64k.mp3
安顺综合广播	国内频道	http://lhttp.qingting.fm/live/5022203/64k.mp3
普洱综合广播	国内频道	http://lhttp.qingting.fm/live/1938/64k.mp3
威远综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500102/64k.mp3
自贡综合广播	国内频道	https://lhttp.qtfm.cn/live/20207784/64k.mp3
大足综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211676/64k.mp3
凉山州综合广播	国内频道	https://lhttp.qingting.fm/live/5022143/64k.mp3
中江综合广播年代音乐994	国内频道	https://lhttp.qtfm.cn/live/20500148/64k.mp3
巧家新闻综合广播 白鹤之声	国内频道	https://lhttp-hw.qtfm.cn/live/20211704/64k.mp3
德阳综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/4987/64k.mp3
保山综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022446/64k.mp3
四川音乐广播	国内频道	https://lhttp.qtfm.cn/live/1110/64k.mp3
Sichuan News 四川综合广播	国内频道	https://lhttp.qingting.fm/live/4906/64k.mp3
兴义市广播电视台	国内频道	https://lhttp-hw.qtfm.cn/live/20500110/64k.mp3
仁寿人民广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021453/64k.mp3
昆明综合广播	国内频道	https://lhttp.qtfm.cn/live/1934/64k.mp3
德宏综合广播	国内频道	https://lhttp.qingting.fm/live/5021850/64k.mp3
南部新闻综合	国内频道	https://lhttp.qingting.fm/live/20525/64k.mp3
南部交通音乐	国内频道	https://lhttp.qingting.fm/live/5022604/64k.mp3
德阳经济生活广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022110/64k.mp3
德宏交通旅游广播	国内频道	https://lhttp.qingting.fm/live/5022548/64k.mp3
贵州故事广播	国内频道	http://satellitepull.cnr.cn/live/wx32gzgsgb/playlist.m3u8?wsSession=d8b4488aebb72eb396f72a83-174701428079898&wsIPSercert=5bb043949891952939522be8c9bd5410
西藏汉语广播	国内频道	http://satellitepull.cnr.cn/live/wxxzhygb/playlist.m3u8?wsSession=d8b4488aebb72eb396f72a83-174700937926481&wsIPSercert=5bb043949891952939522be8c9bd5410
咸阳综合广播	国内频道	https://lhttp.qingting.fm/live/5022397/64k.mp3
天水交通广播	国内频道	http://play.kankanlive.com/live/1735268253198106.m3u8
庄浪综合广播	国内频道	https://play.kankanlive.com/live/1687654064712990.m3u8
通渭综合广播	国内频道	http://play.kankanlive.com/live/1725005604372021.m3u8
天水音乐文艺广播	国内频道	http://play.kankanlive.com/live/1735268150305110.m3u8
天水综合广播	国内频道	http://play.kankanlive.com/live/1735268289979102.m3u8
嘉峪关综合广播	国内频道	https://play.kankanlive.com/live/1754366461934397.m3u8
夏河电视台汉藏双语综合频道	国内频道	http://play.kankanlive.com/live/1711956137852982.m3u8
庆阳新闻综合广播	国内频道	https://play.kankanlive.com/live/1712564707088949.m3u8
陇南综合广播	国内频道	https://play.kankanlive.com/live/1709171646630903.m3u8
白银新闻综合广播	国内频道	https://play.kankanlive.com/live/1720516773210367.m3u8
敦煌之声	国内频道	https://play.kankanlive.com/live/1698383289889932.m3u8
临夏综合广播	国内频道	https://play.kankanlive.com/live/1719371517772901.m3u8
嘉峪关交通广播	国内频道	https://play.kankanlive.com/live/1677655747873919.m3u8
陕西青少广播	国内频道	http://live.ximalaya.com/radio-first-page-app/live/870/64.m3u8
定西综合广播	国内频道	https://play.kankanlive.com/live/1745232015441290.m3u8
定西交通广播	国内频道	https://play.kankanlive.com/live/1745231947900292.m3u8
平凉交通广播	国内频道	https://play.kankanlive.com/live/1694762955080949.m3u8
咸阳音乐广播	国内频道	https://hplayer1.juyun.tv/camera/63973146.m3u8
平凉综合广播	国内频道	https://play.kankanlive.com/live/1750649719216047.m3u8
会宁综合广播	国内频道	https://play.kankanlive.com/live/1721805639071291.m3u8
彬州市人民广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2675/64.m3u8?transcode=ts
新疆交通广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/987/64.m3u8?transcode=ts
新疆维语交通文艺广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/1834/64.m3u8?transcode=ts
新疆音乐广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/1364/64.m3u8?transcode=ts
新疆文化旅游广播	国内频道	https://lhttp.qtfm.cn/live/1909/64k.mp3
兵团之声	国内频道	https://lhttp.qtfm.cn/live/5022410/64k.mp3
喀什综合广播	国内频道	https://live.ximalaya.com/radio-first-page-app/live/2773/64.m3u8?transcode=ts
甘肃新闻综合广播	国内频道	https://rscdn.ajmide.com/r_1249/nglive_1249.m3u8
中国交通广播甘肃	国内频道	https://rscdn.ajmide.com/r_2865/nglive_2865.m3u8
银川都市经济广播	国内频道	https://rscdn.ajmide.com/r_1284/nglive_1284.m3u8
甘肃农村广播	国内频道	https://live.gstv.com.cn/live/lpe9j17.m3u8
吉木萨尔综合广播	国内频道	http://218.31.201.189:9000/api/material/local/mnt/yinping1/prog_index.m3u8
陕西新闻广播	国内频道	https://lhttp.qtfm.cn/live/1600/64k.mp3
奎屯综合广播	国内频道	https://lhttp.qtfm.cn/live/20500121/64k.mp3
兰州综合广播	国内频道	https://liveplus.lzr.com.cn/aac_zhgb/HD/live.m3u8
兵团四师可克达拉综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500054/64k.mp3
临夏市综合广播	国内频道	http://124.152.34.102:8030/dUhph2/dUhph2.m3u8
兰州生活文艺广播	国内频道	https://liveplus.lzr.com.cn/aac_shwy/HD/live.m3u8
兰州交通音乐广播	国内频道	https://liveplus.lzr.com.cn/aac_jtyy/HD/live.m3u8
克拉玛依音乐广播	国内频道	https://live-news.kelamayi.com.cn/hls/k971/index.m3u8
延安综合广播	国内频道	https://srs.yanews.cn/audio/FM107-7/index.m3u8
克拉玛依维吾尔语综合广播	国内频道	https://live-news.kelamayi.com.cn/hls/k907/index.m3u8
克拉玛依汉语综合广播	国内频道	https://live-news.kelamayi.com.cn/hls/k926/index.m3u8
安康交通旅游音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/5021862/64k.mp3
安康交通广播	国内频道	http://lhttp.qingting.fm/live/5021862/64k.mp3
西安交通旅游广播	国内频道	https://lhttp-hw.qtfm.cn/live/1611/64k.mp3
西安音乐广播	国内频道	https://lhttp-hw.qtfm.cn/live/1612/64k.mp3
托峰明珠交通音乐	国内频道	https://lhttp.qingting.fm/live/20207780/64k.mp3
安康综合广播	国内频道	http://lhttp.qingting.fm/live/5021861/64k.mp3
宁夏交通广播	国内频道	https://lhttp.qtfm.cn/live/1840/64k.mp3
宝鸡交通旅游广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318128/64k.mp3
轮台之声	国内频道	https://lhttp-hw.qtfm.cn/live/20500099/64k.mp3
塔城市综合广播	国内频道	https://lhttp.qtfm.cn/live/20500145/64k.mp3
西宁交通文艺广播	国内频道	http://lhttp.qingting.fm/live/5022283/64k.mp3
呼图壁县5G智慧电台	国内频道	https://lhttp.qtfm.cn/live/20500188/64k.mp3
兵团二师铁门关综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20211703/64k.mp3
伊犁维语广播	国内频道	http://lhttp.qingting.fm/live/5022688/64k.mp3
阿克苏汉语综合广播城市之声 活力940	国内频道	https://lhttp-hw.qtfm.cn/live/15318550/64k.mp3
乌鲁木齐交通广播	国内频道	https://lhttp.qtfm.cn/live/1919/64k.mp3
察布查尔人民广播	国内频道	https://lhttp.qingting.fm/live/5022610/64k.mp3
伊犁综合广播	国内频道	http://lhttp.qingting.fm/live/20211711/64k.mp3
青海交通音乐广播	国内频道	http://lhttp.qtfm.cn/live/5009/64k.mp3
巴音郭楞交通广播	国内频道	https://lhttp.qingting.fm/live/5022104/64k.mp3
阿克苏市融媒体中心综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500041/64k.mp3
伊犁文艺交通广播	国内频道	https://lhttp.qtfm.cn/live/5022689/64k.mp3
巴音郭楞汉语综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/5022108/64k.mp3?
VOK 库尔勒梨城之声	国内频道	https://lhttp-hw.qtfm.cn/live/20212425/64k.mp3
乌鲁木齐新闻广播	国内频道	https://lhttp.qingting.fm/live/1918/64k.mp3
伊犁哈语广播	国内频道	https://lhttp.qingting.fm/live/5022692/64k.mp3
米东广播	国内频道	https://lhttp-hw.qtfm.cn/live/21001/64k.mp3
乌鲁木齐维语广播	国内频道	https://lhttp.qtfm.cn/live/1923/64k.mp3
渭南综合广播	国内频道	https://lhttp.qingting.fm/live/5022388/64k.mp3
乌鲁木齐旅游音乐广播	国内频道	https://lhttp.qtfm.cn/live/1920/64k.mp3
张掖新闻综合广播	国内频道	http://lhttp.qingting.fm/live/5022096/64k.mp3
宝鸡综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/15318125/64k.mp3
兵团七师胡杨河新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500095/64k.mp3
宁夏音乐广播	国内频道	https://lhttp.qtfm.cn/live/15318294/64k.mp3
甘肃交通广播	国内频道	https://lhttp.qingting.fm/live/3939/64k.mp3
彬州市人民广播电台 mp3	国内频道	https://lhttp-hw.qtfm.cn/live/20500035/64k.mp3
五师人民广播电台双河之声	国内频道	https://lhttp.qtfm.cn/live/20207772/64k.mp3
西安新闻广播	国内频道	https://lhttp.qtfm.cn/live/1610/64k.mp3
兵团八师石河子新闻综合广播	国内频道	https://lhttp-hw.qtfm.cn/live/20500118/64k.mp3
延安交通音乐广播	国内频道	https://srs.yanews.cn/audio/FM98-7/index.m3u8
塔城汉语综合广播	国内频道	https://lhttp.qtfm.cn/live/20500031/64k.mp3
天水综合频道	国内频道	https://lhttp.qtfm.cn/live/20460/64k.mp3
青海新闻综合广播 青海之声	国内频道	http://satellitepull.cnr.cn/live/wx32qhwxzhgb/playlist.m3u8?wsSession=1c983a4091d3a5f8a963629b-174700972161410&wsIPSercert=5bb043949891952939522be8c9bd5410
新疆汉语新闻广播	国内频道	http://satellitepull.cnr.cn/live/wxxjxwgb/playlist.m3u8?wsSession=c650605f64c6488d38b66982-174717961694872&wsIPSercert=29f90b67755e3a4646651f7aa8eb5fd6
宁夏新闻广播	国内频道	http://satellitepull.cnr.cn/live/wxnxxwgb/playlist.m3u8?wsSession=d8b4488aebb72eb396f72a83-174701144043039&wsIPSercert=5bb043949891952939522be8c9bd5410
NPR 24 Hour Program Stream	国际频道	http://npr-ice.streamguys1.com/live.mp3
Radio Paradise Main Mix	国际频道	http://stream-uk1.radioparadise.com/aac-320
Ambient Sleeping Pill	国际频道	http://radio.stereoscenic.com/asp-h
星岛中文电台国语广播	国际频道	http://nap.casthost.net:8759/;?icy=http
WKDM 纽约华语广播国语台	国际频道	https://video1.getstreamhosting.com:8292/stream?.mp3
Lofi 24/7	国际频道	http://usa9.fastcast4u.com/proxy/jamz?mp=/1
Radio Paradise Rock Mix	国际频道	http://stream.radioparadise.com/rock-320
Radio Paradise Main Mix 128	国际频道	http://stream.radioparadise.com/aac-128
Frisky	国际频道	http://stream2.friskyradio.com/frisky_mp3_hi
Radio Motown	国际频道	https://broadcast.miami/proxy/motown?mp=/stream/;
SmoothJazz.com +	国际频道	https://smoothjazz.cdnstream1.com/2585_64.aac
SmoothJazz.com	国际频道	https://smoothjazz.cdnstream1.com/2585_128.mp3
metal rock radio	国际频道	https://kathy.torontocast.com:2800/;
美国中文电台-西雅图	国际频道	http://kxparadio.serverroom.us:5852/stream.mp3
Radio Paradise Mellow Mix	国际频道	http://stream.radioparadise.com/mellow-320
Jazz24	国际频道	https://knkx-live-a.edge.audiocdn.com/6285_256k
美国中文电台-旧金山	国际频道	http://radiokest.serverroom.us:6670/;?type=http&nocache=3295
Big R Radio - 80s Metal FM	国际频道	http://bigrradio.cdnstream1.com/5186_128
BBC Radio 6 Music	国际频道	http://as-hls-ww-live.akamaized.net/pool_81827798/live/ww/bbc_6music/bbc_6music.isml/bbc_6music-audio%3d320000.norewind.m3u8
BBC Radio 4	国际频道	http://as-hls-ww-live.akamaized.net/pool_55057080/live/ww/bbc_radio_fourfm/bbc_radio_fourfm.isml/bbc_radio_fourfm-audio%3d128000.norewind.m3u8
BBC Radio 2	国际频道	http://as-hls-ww-live.akamaized.net/pool_74208725/live/ww/bbc_radio_two/bbc_radio_two.isml/bbc_radio_two-audio%3d128000.norewind.m3u8
BBC Radio 4 Extra	国际频道	http://as-hls-ww-live.akamaized.net/pool_26173715/live/ww/bbc_radio_four_extra/bbc_radio_four_extra.isml/bbc_radio_four_extra-audio%3d128000.norewind.m3u8
BBC News HD	国际频道	https://vs-hls-push-ww-live.akamaized.net/x=4/i=urn:bbc:pips:service:bbc_news_channel_hd/t=3840/v=pv14/b=5070016/main.m3u8
Radio Caroline	国际频道	http://78.129.202.200:8040/;
BBC Radio 3	国际频道	http://as-hls-ww-live.akamaized.net/pool_23461179/live/ww/bbc_radio_three/bbc_radio_three.isml/bbc_radio_three-audio%3d128000.norewind.m3u8
Smooth Chill	国际频道	https://media-ssl.musicradio.com/ChillMP3
CAPITAL - The UK's No.1 Hit Music...	国际频道	https://media-ssl.musicradio.com/CapitalUK
Gold	国际频道	https://media-ssl.musicradio.com/GoldMP3
BBC World Service	国际频道	https://stream.live.vc.bbcmedia.co.uk/bbc_world_service
Capital Dance	国际频道	https://icecast.thisisdax.com/CapitalDanceMP3
BBC Live News	国际频道	http://as-hls-ww-live.akamaized.net/pool_53367543/live/ww/bbc_sounds_news/bbc_sounds_news.isml/bbc_sounds_news-audio%3d48000.norewind.m3u8
Radio X Classic Rock	国际频道	https://media-ice.musicradio.com/RadioXClassicRockMP3
Heart 90s	国际频道	https://media-ssl.musicradio.com/Heart90sMP3
BBC Radio 5 Live	国际频道	http://as-hls-ww-live.akamaized.net/pool_89021708/live/ww/bbc_radio_five_live/bbc_radio_five_live.isml/bbc_radio_five_live-audio%3d128000.norewind.m3u8
Heart 80s	国际频道	https://media-ssl.musicradio.com/Heart80sMP3
Capital XTRA	国际频道	https://media-the.musicradio.com/CapitalXTRALondonMP3
Classic FM Calm	国际频道	https://media-ice.musicradio.com/ClassicFMCalmMP3
Classic FM Movies	国际频道	https://media-ice.musicradio.com/ClassicFMMoviesMP3
LBC News	国际频道	https://media-ssl.musicradio.com/LBCNewsUK
BBC Radio 3 Unwind	国际频道	http://as-hls-ww-live.akamaized.net/pool_30624046/live/ww/bbc_radio_three_unwind/bbc_radio_three_unwind.isml/bbc_radio_three_unwind-audio%3d128000.norewind.m3u8
BBC Radio 1	国际频道	http://as-hls-ww-live.akamaized.net/pool_01505109/live/ww/bbc_radio_one/bbc_radio_one.isml/bbc_radio_one-audio%3d128000.norewind.m3u8
Heart Xmas	国际频道	http://media-ice.musicradio.com/HeartXmasMP3
Heart UK	国际频道	http://media-ice.musicradio.com/HeartUKMP3
Worldwide FM	国际频道	https://worldwide-fm.radiocult.fm/stream
LBC London	国际频道	http://media-ice.musicradio.com/LBCUKMP3Low
Jazz London Radio	国际频道	http://radio.canstream.co.uk:8075/live.mp3
Smooth Radio +	国际频道	http://media-the.musicradio.com/SmoothLondon
Classic FM	国际频道	http://media-ice.musicradio.com/ClassicFMMP3
Heart London 106.2	国际频道	http://media-ice.musicradio.com/HeartLondon
Heart	国际频道	http://media-the.musicradio.com/HeartNorthLancsCumbria
Radio X	国际频道	http://media-the.musicradio.com/RadioXUK
Heart Dance	国际频道	https://media-ssl.musicradio.com/HeartDanceMP3
BBC Arabic	国际频道	https://stream.live.vc.bbcmedia.co.uk/bbc_arabic_radio
Classic FM HD	国际频道	https://ice-sov.musicradio.com/ClassicFMHD?hdauth=:2000000000:a290d4b39a16153061d4c743008b9fe8d424a7e5ec6469d40acf51fdcd336e80
Intamixx 80s 90s Radio UK	国际频道	https://radio.intamixx.uk:8443/radio2
Smooth Christmas	国际频道	https://media-ice.musicradio.com/SmoothXmasMP3
Radio Canada Ici Musique - Quebec...	国际频道	https://rcavliveaudio.akamaized.net/hls/live/2006650/M-7QQUE0_QUE/master.m3u8
CBC Radio 1 Toronto	国际频道	https://cbcradiolive.akamaized.net/hls/live/2041036/ES_R1ETR/master.m3u8
Ambient Art Sound	国际频道	https://ambientartsound.skydesignltd.com:8000/radio.mp3?refresh=1652750904243
70 80 90 Vibrazioni Rock Radio	国际频道	https://maggie.torontocast.com:2020/stream/vibrazionirockradio
ICI Radio-Canada Premiere Montreal	国际频道	https://rcavliveaudio.akamaized.net/hls/live/2006635/P-2QMTL0_MTL/playlist.m3u8
Calm Radio - Mozart	国际频道	http://streams.calmradio.com:7328/stream
Calm Radio - Bach	国际频道	http://streams.calmradio.com:6828/stream
Dead Moon Radio	国际频道	https://stream.deadmoonradio.com/listen/live/DeadMoonRadio.mp3
00-Radio Canada Montreal	国际频道	https://rcavliveaudio.akamaized.net/hls/live/2006635/P-2QMTL0_MTL/adaptive_192/master.m3u8
Suite Jazz Radio	国际频道	https://jenny.torontocast.com:2000/stream/suitejazzradio
THE LYNX CLASSIC ROCK	国际频道	http://rock-lynxradio.radioca.st/stream
AI Metal Radio	国际频道	https://radio.aimetalradio.com/stream.mp3?src=radiobrowser
CBC Radio 1 Vancouver	国际频道	https://cbcradiolive.akamaized.net/hls/live/2041050/ES_R1PVC/master.m3u8
Nature Radio Rain	国际频道	https://maggie.torontocast.com:2020/stream/natureradiorain
CBC Music Eastern	国际频道	https://cbcradiolive.akamaized.net/hls/live/2041057/ES_R2ETR/master.m3u8
REGGAE CHILL CAFE	国际频道	https://maggie.torontocast.com:2020/stream/reggaechillcafe
CBC Radio 1 Calgary	国际频道	https://cbcradiolive.akamaized.net/hls/live/2041039/ES_R1MCG/master.m3u8
#1 RdMix Love Songs	国际频道	https://maggie.torontocast.com:2020/stream/rdmixlovesongs
DKFM Shoegaze Radio	国际频道	https://kathy.torontocast.com:2005/stream
CBC Radio 1 Ottawa	国际频道	https://cbcradiolive.akamaized.net/hls/live/2041037/ES_R1ETT/adaptive_128/chunklist_ao.m3u8
Coast to Coast AM - DOPEBEAT	国际频道	https://radio.dopebeat.xyz/C2C
ABC Jazz	国际频道	https://streaming.abc-cdn.net.au/audio/hls/abcjazz.m3u8?source=web
102.5 ABC Perth	国际频道	https://streaming.abc-cdn.net.au/audio/hls/localperth.m3u8?source=web
ABC triple j	国际频道	https://streaming.abc-cdn.net.au/audio/hls/triplejnsw.m3u8?source=web
ABC Radio Australia English	国际频道	https://streaming.abc-cdn.net.au/audio/hls/raeng.m3u8?source=web
702 ABC Sydney	国际频道	https://streaming.abc-cdn.net.au/audio/hls/localsydney.m3u8?source=web
612 ABC Brisbane	国际频道	https://streaming.abc-cdn.net.au/audio/hls/localbrisbane.m3u8?source=web
774 ABC Melbourne	国际频道	https://streaming.abc-cdn.net.au/audio/hls/localmelbourne.m3u8?source=web
Biloela 4BRZ 89.7MHz FM The Breeze...	国际频道	https://s8.yesstreaming.net:17065/BrzCNQ
All Time Hits Radio Christmas - Me...	国际频道	http://167.114.11.80:2044/;
AC878 澳洲华语FM电台	国际频道	https://stream4.rcast.net/71937/#?.mp3
Middle East Radio 87.6 FM Melbourn...	国际频道	http://hyades.shoutca.st:8998/live
2SM Sydney	国际频道	https://cast4.asurahosting.com/proxy/2sm1269/stream
全澳华语广播华厦之声	国际频道	http://46.4.40.246:8059/stream
ABC Classic	国际频道	https://streaming.abc-cdn.net.au/audio/hls/classicfmnsw.m3u8?source=web
sleep radio	国际频道	http://65.109.81.84:9851/stream
Easy 80s	国际频道	http://procyon.shoutca.st:8032/;
Gaia FM New Zealand	国际频道	http://s2.stationplaylist.com:9000/gaiafm.aac
RADIO PANJABI	国际频道	https://s20.reliastream.com/stream/8134
Radio Chinese	国际频道	https://s26.myradiostream.com/:20274/listen.mp3?nocache=1628504081
Wandering Sheep Radio - Christian...	国际频道	http://radio.wanderingsheep.tv:8021/christianjazz
GEM New Wave Radio	国际频道	http://95.217.34.48:8928/stream
Deephouse radio	国际频道	http://ec1.everestcast.host:1490/stream?xi1amefeqvksbquhue3jidp6boikushz
Dublin Digital Radio	国际频道	https://dublin-digital-radio.radiocult.fm/stream
Raidio Ri-Ra	国际频道	http://icy-zurich.mpbnl.nl/rrr
Christmas FM Classical & Carols	国际频道	https://christmasfm.cdnstream1.com/2549_64.aac
Irish Pub Radio	国际频道	http://solid24.streamupsolutions.com:8026/stream
Christmas FM	国际频道	https://christmasfm.cdnstream1.com/2547_128.mp3?listenerId=esAdblock0724411&aw_0_1st.playerid=esPlayer&aw_0_1st.skey=1671316064&aw_0_req.gdpr=false
Ceol FM	国际频道	http://ceol.fm:8000/live
92.5 Phoenix FM	国际频道	https://audio-edge-5r6yd.cdg.o.radiomast.io/cfee4afe-9f7e-4902-84bd-807f6b5d1c02
Raidio na Life	国际频道	http://beryl.streamguys.com:5010/live
PlayFm Dublin	国际频道	https://stream.playfmdublin.com/radio192.mp3
Christmas FM Classical	国际频道	https://christmasfm.cdnstream1.com/2549_128.mp3?listenerId=94d1ac3bf877b65e4e17cd7e9bfec132&aw_0_1st.playerid=esPlayer&aw_0_1st.skey=1692448390
Christmas FM Ireland	国际频道	https://christmasfm.cdnstream1.com/2547_128.mp3?listenerId=esTrackblock097016&aw_0_1st.playerid=esPlayer&aw_0_1st.skey=1692448019
West Cork FM	国际频道	http://lyra.shoutca.st:8147/live
神 长田FMわぃわぃ	国际频道	https://tcc117.jp/fmyy/asx/simulbroadcast.mp3
J-Pop Sakura	国际频道	http://quincy.torontocast.com:2070/stream.mp3
City Pop One	国际频道	http://65.21.61.215:8000/citypopone
yamanakako from Fuji Iyashinomori...	国际频道	http://mp3s.nc.u-tokyo.ac.jp/Fuji_CyberForest.mp3
Japan Hits - asia DREAM radio	国际频道	http://quincy.torontocast.com:2020/stream.mp3
otohama Coastal Soundscape from Th...	国际频道	http://mp3s.nc.u-tokyo.ac.jp/OTSUCHI_CyberForest.mp3
FM Kahoku 78.7	国际频道	http://radio.kahoku.net:8000/;
Jazz Sakura	国际频道	http://kathy.torontocast.com:3330/stream/1/?esPlayer&cb=82181.mp3
Kawaii Anime Radio	国际频道	http://158.69.227.214:8137/stream
Listen.Moe JPop	国际频道	https://listen.moe/stream
NHK-FM	国际频道	http://mnet.x10.mx/nhkfm.m3u8
An Opera Celebration	国际频道	https://mpc1.mediacp.eu/stream/beethoveninsequence
Retro-Ko Radio	国际频道	https://radio.retroko.com/listen/retroko/radio.mp3
Fred Film Radio	国际频道	https://s10.webradio-hosting.com/proxy/fredradiojp/stream
J-Club Powerplay HipHop	国际频道	https://kathy.torontocast.com:3350/;?shoutcast
Radi.fm 中文古典音乐	国际频道	https://live.radi.fm/stream/zh.aac
J-Pop Powerplay Kawaii	国际频道	https://kathy.torontocast.com:3060/;?shoutcast
Beethoven Piano Sonatas	国际频道	https://mpc1.mediacp.eu/stream/globaltopcharts
SOUND UP STATION NFRS	国际频道	https://stream2.rcast.net/70945
Ottava	国际频道	http://ottava2.out.airtime.pro:8000/ottava2_a
J1 HITS	国际频道	https://jenny.torontocast.com:2000/stream/J1HITS?_=184325
CBS FM	国际频道	https://zstream.win/radio/cbs/musicfm
SCN - Seongseo Community FM	国际频道	http://115.85.182.39/scnfm
麻浦FM	国际频道	http://115.85.182.39/mapofm?type=.mp3
MBC Munhwa BangsongU	国际频道	http://211.33.246.4:32954/radio_fm/myStream.sdp/playlist.m3u8
EBS TV-e	国际频道	http://ebsonair.ebs.co.kr/plus3familypc/familypc1m/playlist.m3u8
MBC U	国际频道	http://211.33.246.4:32954/radio_fm/myStream.sdp/chunklist_w348337231.m3u8
EBS TV-1	国际频道	http://ebsonair.ebs.co.kr/groundwavefamilypc/familypc1m/playlist.m3u8
MBC FM	国际频道	http://211.33.246.4:32954/radio_stfm/myStream.sdp/chunklist_w392819215.m3u8
SoneFM	国际频道	http://115.85.182.39/sonefm
EBS TV-Kids	国际频道	http://ebsonairios.ebs.co.kr/ebsufamilypc/familypc1m/playlist.m3u8
EBS TV-2	国际频道	http://ebsonair.ebs.co.kr/ebs2familypc/familypc1m/playlist.m3u8
YTN 广播	国际频道	http://zstream.win/radio/ytn/radio
TBN 交通台	国际频道	http://radio2.tbn.or.kr:1935/gyeongin/myStream/playlist.m3u8
MapoFM	国际频道	http://onair.mapofm.net/mapofm
Korean city pop	国际频道	http://65.21.61.215:8000/citypoptwo
ARA FM	国际频道	http://141.164.38.238/listen/ara_fm/radio.mp3
CBS Power	国际频道	https://lhttp-hw.qtfm.cn/live/15318233/64k.mp3
OBS 广播	国际频道	https://vod3.obs.co.kr:444/live/obsstream1/radio.stream/playlist.m3u8
CBS JOY4U	国际频道	https://m-aac.cbs.co.kr/mweb_cbscmc/_definst_/cbscmc.stream/playlist.m3u8
FEBC Seoul 106.9 FM	国际频道	http://mlive2.febc.net:1935/live/seoulfm/playlist.m3u8
JeonjuFM	国际频道	http://radiostream.communityradio.kr/jcfm1
WOWCCM	国际频道	http://wowccm.iptime.org:8000/stream/1/
CPBC TV	国际频道	http://onair1.cpbc.co.kr:1935/tv/mp4:live720/playlist.m3u8
TBS	国际频道	https://cdnfm.tbs.seoul.kr/tbs/_definst_/tbs_fm_web_360.smil/chunklist.m3u8
FEBC	国际频道	http://mlive2.febc.net:1935/live/jejufm/playlist.m3u8
Listen.moe Kpop	国际频道	https://listen.moe/kpop/fallback
EBS	国际频道	http://ebsonairiosaod.ebs.co.kr/fmradiobandiaod/bandiappaac/playlist.m3u8
Arirang Radio	国际频道	http://amdlive-ch03-ctnd-com.akamaized.net/arirang_3ch/arirang_3ch_audio/chunklist_b128000.m3u8
Gugak FM	国际频道	https://mgugaklive.nowcdn.co.kr/gugakradio/gugakradio.stream/playlist.m3u8
TBS e	国际频道	https://cdnefm.tbs.seoul.kr/tbs/_definst_/tbs_efm_web_360.smil/chunklist.m3u8
京仁放送	国际频道	https://stream.ifm.kr/live/aod1/playlist.m3u8
Big B Radio - Kpop	国际频道	https://antares.dribbcast.com/proxy/kpop?mp=/s
天空湖水24	国际频道	https://cast2.sayclub.com/saycast2/24sky/llhls.m3u8
Channel News Asia TV	国际频道	http://d2e1asnsl7br7b.cloudfront.net/7782e205e72f43aeb4a48ec97f66ebbe/index_5.m3u8
973FM Blasts That Last	国际频道	http://c16.radioboss.fm:8115/autodj
Radio Melody with Brother Bjorn	国际频道	http://ssl.geckohost.nz:9191/autodj
XRadio: The Worldwide Superstation	国际频道	http://xradio.zone:9420/stream.mp3
Beam FM	国际频道	https://beamfm.streeemer.com/listen/beam_fm/radio.aac
Jazz Lounge	国际频道	http://eu8.fastcast4u.com:5068/;
Alam MayaFM	国际频道	http://192.99.8.192:3142/;
FFM	国际频道	http://167.114.131.90:5968/ffm
Dunia Muzik FM	国际频道	http://185.109.169.80:8009/stream
Wheelerz Net Radio	国际频道	http://167.114.131.90:5448/stream/
Rentak Pelangi MuzikFM	国际频道	http://stream.tujuh.my/proxy/rpmfm/stream
Rentak Pelangi Muzik FM	国际频道	http://stream.tujuh.my:8006/stream
LTFM Radio	国际频道	http://live.ltfmonline.com:8000/stream
GMM25: digital TV channel 25	国际频道	https://fastly.live.brightcove.com/6392745120112/ap-southeast-1/6415628290001/eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJob3N0IjoicWN6dGF6LmVncmVzcy5wcHRpOHciLCJhY2NvdW50X2lkIjoiNjQxNTYyODI5MDAwMSIsImVobiI6ImZhc3RseS5saXZlLmJyaWdodGNvdmUuY29tIiwiaXNzIjoiYmxpdmUtcGxheWJhY2stc291cmNlLWFwaSIsInN1YiI6InBhdGhtYXB0b2tlbiIsImF1ZCI6WyI2NDE1NjI4MjkwMDAxIl0sImp0aSI6IjYzOTI3NDUxMjAxMTIifQ.w9Q_oqsE_WFClGF5tLVDtHnz5zfHHgNpumxVYNx4yYw/playlist-hls.m3u8
Isan	国际频道	http://radio11.plathong.net:8900/stream.mp3
88.5 MHz. Voice of Navy	国际频道	http://rcp.plathong.net:7346/;?type=http&nocache=283
Smooth 105.5	国际频道	http://rstream.mcot.net:8000/fm1055
Phuket Global Radio	国际频道	https://radio.spectrummediasolutions.co.uk/listen/phuket_global_radio/radio.mp3
JS100	国际频道	http://103.246.19.203:8004/stream?type=http&nocache=145
泰语台1	国际频道	http://radio1.siamlivehost.com:8001/;
BEATs FM	国际频道	https://radio14.plathong.net/7208/;stream.mp3
泰语台2	国际频道	http://media.login.in.th:8200/;stream.mp3
106 Family News Radio	国际频道	https://radio11.plathong.net/7138/;stream.mp3
泰语台3	国际频道	http://radio11.plathong.net:8896/;stream.mp3
泰语台4	国际频道	https://radio10.plathong.net/7238/;stream.mp3
93.5 Top Radio FM	国际频道	https://a10.asurahosting.com:8250/radio.mp3
泰语台5	国际频道	https://radio10.plathong.net/7110/;stream.mp3
Bangkok Community Radio	国际频道	https://bcr.radiocult.fm/stream
泰语台6	国际频道	http://122.155.16.48:8955/;stream.mp3
VIET RADIO 1560	国际频道	http://71.4.56.20/3rdout/radio.hou.std2/icecast.audio
FM HANOI	国际频道	http://222.252.21.96:8000/HANOI96
Ha Noi Community Radio	国际频道	https://ha-noi-community-radio.radiocult.fm/stream
Brigada News FM Zamboanga	国际频道	http://18.141.67.248:8018/stream/1/
Tunog Pinoy Power FM	国际频道	http://streamnavs.net:8143/live
Brigada News FM Cebu	国际频道	http://18.141.67.248:8026/stream/1/
DZTV DepEd Radio	国际频道	http://58.97.187.52:5007/rp4
DZRH	国际频道	https://azura.dzrh.com.ph/listen/dzrh_manila/radio.mp3
Hope FM Kenya	国际频道	https://a5.asurahosting.com:7530/radio.mp3
Christmas Radio Philippines - Powe...	国际频道	https://us1.amfmph.com/ssl/christmasradio?mp=/stream&1641738050672
89.1 LOVE FM	国际频道	https://eu8.fastcast4u.com/proxy/lovefmradio?mp=/1&1729057858413
DYHP 612 RMN Cebu	国际频道	https://de3.amfmph.com/ssl/rmncebu?mp=%2Fstream
Radyo Pilipinas 1	国际频道	http://58.97.187.52:5001/rp1
V Radio	国际频道	http://202.147.199.100:8000/;stream.nsv
Wijaya FM Surabaya	国际频道	http://wijayafm.onlivestreaming.net:9880/stream?
Suara Surabaya FM	国际频道	http://c5.siar.us/proxy/ssfm/stream
Kis	国际频道	http://103.246.184.62:1935/noice_kisfm/kisfm/chunklist_w1678859544.m3u8
Gen 98.7 FM Jakarta	国际频道	http://103.246.184.62:1935/noice_genfm/genfm/chunklist_w279187457.m3u8
Jak	国际频道	http://103.246.184.62:1935/noice_jakfm/jakfm/chunklist_w1246572933.m3u8
Mendhut FM	国际频道	http://c4.siar.us:8790/;
TikTok Hits	国际频道	https://tiktokhits.funstream.net/listen/tiktokhits/radio.aac
Vocaloid Radio	国际频道	http://curiosity.shoutca.st:8019/stream
Elgangga FM	国际频道	https://b.alhastream.com:5140/radio
Radio Mirchi masti	国际频道	http://162.244.80.118:9460/stream.mp3
Vividh Bharti Mumbai	国际频道	https://airhlspush.pc.cdn.bitgravity.com/httppush/hlspbaudio011/hlspbaudio011_Auto.m3u8
Hindi Gold Radio	国际频道	https://azuracast.vibesounds.in:8010/radio.mp3
AIR Fm Gold Delhi	国际频道	https://airhlspush.pc.cdn.bitgravity.com/httppush/hlspbaudio005/hlspbaudio00564kbps.m3u8
Radio BollyFm	国际频道	http://stream.radiobollyfm.in:8201/hd?t=1526570335
Fnf.Fm Hindi	国际频道	http://192.99.8.192:5032/;stream
2B! Radio Sangam Shri Ram	国际频道	http://dard.out.airtime.pro:8000/dard_a
All India Radio News 24X7	国际频道	https://airhlspush.pc.cdn.bitgravity.com/httppush/hlspbaudio002/hlspbaudio002_Auto.m3u8
Gazal Radio London	国际频道	https://streaming.webhostnepal.com/8018/stream
Radio 24	国际频道	https://s7.everestcast.com:1155/stream
Vividh Bharati 102.8 FM in Hyderab...	国际频道	https://air.pc.cdn.bitgravity.com/air/live/pbaudio034/playlist.m3u8
Radio Gaana	国际频道	https://sp14.instainternet.com/8044/stream
Radio Hotstar	国际频道	https://leo.streamerr.co/8004/stream
Radio Paloma	国际频道	http://icepool.silvacast.com/RADIOPALOMA.mp3
King Dub Radio	国际频道	http://london-dedicated.myautodj.com:8862/stream
Yoga Chill	国际频道	http://178.32.111.41:8027/stream-128kmp3-YogaChill
Radio Meuh	国际频道	http://radiomeuh.ice.infomaniak.ch/radiomeuh-128.mp3
FIP Cultes	国际频道	http://radio-metadata.fr:8000/fipcultes
Jazz Radio Blues	国际频道	http://jazzblues.ice.infomaniak.ch/jazzblues-high.mp3
Jazz Radio Soul	国际频道	http://jazz-wr10.ice.infomaniak.ch/jazz-wr10-128.mp3
Radio FG at work	国际频道	http://stream.rcs.revma.com/2v1zz979n98uv
La Grosse Radio Reggae	国际频道	http://hd.lagrosseradio.info/lagrosseradio-reggae-192.mp3
Radio RaiSport	国际频道	https://icecdn-19d24861e90342cc8decb03c24c8a419.msvdn.net/icecastRelay/S74167340/mmNY37FME5Zl/icecast
Radio Italia	国际频道	https://radioitaliasmi.akamaized.net/hls/live/2093120/RISMI/master.m3u8
Radio Italia Solo Musica Italiana	国际频道	https://radioitaliasmi.akamaized.net/hls/live/2093120/RISMI/stream01/streamPlaylist.m3u8
RDS 100% Grandi Successi	国际频道	https://stream.rds.radio/audio/rds.stream_aac64/chunklist.m3u8
One Dance	国际频道	http://ice10.fluidstream.net/rn1_2.mp3
Radio Kiss Kiss Hits	国际频道	http://ice08.fluidstream.net/kk_hits.aac
Radio Italia Anni 60 - Trentino Al...	国际频道	http://ice10.fluidstream.net/anni60tn.aac
Rai Radio 2	国际频道	http://icecdn-19d24861e90342cc8decb03c24c8a419.msvdn.net/icecastRelay/S35942484/yp5F67151K92/icecast
Radio Popolare	国际频道	http://livex.radiopopolare.it/radiopop
Radio Maria	国际频道	http://dreamsiteradiocp.com:8092/;
RDS relax	国际频道	http://icstream.rds.radio/rdsrelax
Radio Birikina	国际频道	http://wma01.fluidstream.net/birikina
RDS - Radio Dimensione Suono	国际频道	https://stream.rds.radio/audio/rds.stream_aac/playlist.m3u8
Radio m2o - On Air	国际频道	https://streamcdnb3-4c4b867c89244861ac216426883d1ad0.msvdn.net/radiom2o/radiom2o/play1.m3u8
Radio Piterpan	国际频道	http://wma01.fluidstream.net/piterpan
Tele Radio Stereo	国际频道	http://trsw.inmystream.info:8068/;stream.mp3
Rai Radio Classica Filodiffusione	国际频道	http://icestreaming.rai.it/5.mp3
70 80 90	国际频道	https://rblive.it:8170/radio.mp3
Loca FM Urban	国际频道	http://locafm02.we4stream.com:8015/live
Chocolate FM	国际频道	http://streaming5.elitecomunicacion.es:8082/live32.aac
COPE + Sevilla	国际频道	http://wecast09-h-cloud.flumotion.com/copesedes/sevilla-mas.mp3
1000 HITS 80s	国际频道	http://c2.auracast.net:8048/stream
RNE Radio 3	国际频道	https://rtvelivestream.rtve.es/rtvesec/rne/rne_r3_main.m3u8
Loca FM live	国际频道	http://s3.we4stream.com:8045/liv
Soundtrack Radio Station	国际频道	http://quincy.torontocast.com:2410/stream
NPO	国际频道	https://icecast.omroep.nl/3fm-bb-mp3
NPO Radio 5	国际频道	https://icecast.omroep.nl/radio5-sb-aac
NPO Radio 1	国际频道	https://icecast.omroep.nl/radio1-bb-aac
NPO 2	国际频道	http://icecast.omroep.nl/radio2-bb-aac
NPO Klassiek	国际频道	https://icecast.omroep.nl/radio4-bb-mp3
Instrumentals Forever	国际频道	http://quincy.torontocast.com:1910/stream
MyNoise Space Odyssey	国际频道	http://spaceodyssey-mynoise.radioca.st/stream
BEST OLDIES RADIO	国际频道	https://a8.asurahosting.com:8090/radio.mp3
Instrumental Radio	国际频道	http://streams.shoutcastsolutions.com:8599/stream
VRT - NWS	国际频道	http://progressive-audio.vrtcdn.be/content/fixed/11_11niws-snip_hi.mp3
VRT Radio 1	国际频道	https://f8e0a3fc90d142e68cd424a56b220f0d.mediatailor.us-east-1.amazonaws.com/v1/manifest/7c1b669ef36eb1e845184b6345b06cd264fc4eb7/5bzs1cW9_vrt-audio-only-v1/d65e4279-e3bc-4151-af02-02ffe699135d/0.m3u8
MyNoise Drone Zone	国际频道	http://dronezone-mynoise.radioca.st/stream
1.FM - Dance One Radio	国际频道	http://strm112.1.fm/dance_mobile_mp3
1.FM - BOM Psytrance Radio	国际频道	http://strm112.1.fm/psytrance_mobile_mp3
1.FM - Ibiza Chill Tropical	国际频道	http://strm112.1.fm/ibizachill_mobile_mp3?aw_0_req.gdpr=true
1.FM - Always-Christmas Radio	国际频道	http://strm112.1.fm/christmas_mobile_mp3
1.FM - Chillout Lounge Radio	国际频道	http://strm112.1.fm/chilloutlounge_mobile_mp3
1.FM - Rock Classics Radio	国际频道	http://strm112.1.fm/rockclassics_mobile_mp3
1.FM - Alternative Rock X Hits Rad...	国际频道	http://strm112.1.fm/x_mobile_mp3
1.FM - Disco Ball 70's-80's Radio	国际频道	http://strm112.1.fm/disco_mobile_mp3
1.FM - Costa Del Mar	国际频道	http://strm112.1.fm/costadelmarchillout_mobile_mp3
1.FM - Absolute Trance Radio	国际频道	http://strm112.1.fm/trance_mobile_mp3
1.FM - Absolute Pop Latino Radio	国际频道	http://strm112.1.fm/latino_mobile_mp3
1.FM - Movie Soundtrack	国际频道	http://strm112.1.fm/moviesoundtracks_mobile_mp3
1.FM - Deep Techno & Deep House	国际频道	http://strm112.1.fm/deeptech_mobile_mp3
1.FM - Bombay Beats India Radio	国际频道	http://strm112.1.fm/bombaybeats_mobile_mp3
1.FM - Deep House Radio	国际频道	http://strm112.1.fm/deephouse_mobile_mp3
1.FM - Classic Country Radio	国际频道	http://strm112.1.fm/ccountry_mobile_mp3
1.FM - Bay Smooth Jazz Radio	国际频道	http://strm112.1.fm/smoothjazz_mobile_mp3
1.FM - Otto's Baroque Music Radio	国际频道	http://strm112.1.fm/baroque_mobile_mp3
1.fm Otto's Baroque music	国际频道	http://strm112.1.fm/baroque_mobile_aac
1.FM - Cafe Radio	国际频道	http://strm112.1.fm/caferadio_mobile_mp3
1.FM - Amsterdam Trance Radio	国际频道	http://strm112.1.fm/atr_mobile_mp3
1.FM - Ambient Psychill	国际频道	http://strm112.1.fm/ambientpsy_mobile_mp3
1.FM - Blues Radio	国际频道	http://strm112.1.fm/blues_mobile_mp3
Traxx FM - Ambient	国际频道	http://traxx011.ice.infomaniak.ch/traxx011-low.mp3
1.fm Otto's Classical music	国际频道	https://strm112.1.fm/classical_mobile_aac
ORF Radio Wien	国际频道	http://orf-live.ors-shoutcast.at/wie-q1a
ORF Radio Wien | HQ	国际频道	http://orf-live.ors-shoutcast.at/wie-q2a
ORF Radio Steiermark | HQ	国际频道	http://orf-live.ors-shoutcast.at/stm-q2a
O1 | ORF | HQ	国际频道	http://orf-live.ors-shoutcast.at/oe1-q2a
O1 | ORF	国际频道	http://orf-live.ors-shoutcast.at/oe1-q1a
ORF Tirol	国际频道	http://orf-live.ors-shoutcast.at/tir-q1a
ORF Radio Niederosterreich | HQ	国际频道	http://orf-live.ors-shoutcast.at/noe-q2a
Antenne Steiermark	国际频道	http://live.antenne.at/as
Radio Burgenland HQ	国际频道	http://orf-live.ors-shoutcast.at/bgl-q2a
ORF Radio Karnten	国际频道	http://ors-sn02.ors-shoutcast.at/ktn-q1a
Energy NRJ Innsbruck	国际频道	http://stream1.energy.at:8000/ibk
Radio Xmas	国际频道	http://www.radio-xmas.at:443/xmas?1512905036085
Radino - Mein Kinderradio Wien 103...	国际频道	http://stream01.zogl.net:8906/stream
Energy	国际频道	http://stream1.energy.at:8000/vie
Radio Klassik Stephansdom	国际频道	http://radioklassikstephansdom.ice.infomaniak.ch/radioklassikstephansdom.mp3
Antenne Karnten Partyhitmix	国际频道	http://live.antenne.at/ost
Antenne Karnten	国际频道	http://live.antenne.at/ak
RDP Africa	国际频道	https://streaming-live.rtp.pt/liveradio/rdpafrica80a/playlist.m3u8
4Drive Jazz	国际频道	http://radio.streemlion.com:1150/stream
Hiper FM	国际频道	http://195.23.85.126:9500/;
RDP Internacional	国际频道	https://streaming-live.rtp.pt/liveradio/rdpint80a/playlist.m3u8
Antena 1	国际频道	http://streaming-live.rtp.pt/liveradio/antena180a/playlist.m3u8
SuperFM	国际频道	https://play.radioregional.pt:8210/stream/2/;/stream.mp3
OXIGENIO	国际频道	http://proic1.evspt.com/oxigenio_aac
Radio Regional - Portugal	国际频道	https://play.radioregional.pt/stream/1/
Antena 3	国际频道	https://streaming-live.rtp.pt/liveradio/antena380a/playlist.m3u8?DVR
Alto Tamega FM	国际频道	http://188.93.231.97:9300/;
MetalON - The Heavy	国际频道	https://radiometalon.com/radio/8000/radio.mp3
RUC Radio Universidade de Coimbra	国际频道	http://stream.ruc.pt/high
Rap/Hip Hop	国际频道	http://185.32.188.17:8097/stream
Benfica FM	国际频道	https://default.benficaplay.cdn.videokit.cloud/out/v1/benficaplay-default/benficaplay_benficaplay-radio_08de155dbd06_audio/benficaplay_benficaplay-radio_08de155dbd06_hls/benficaplay-radio-hls.m3u8
Antena 1 Acores	国际频道	https://streaming-live.rtp.pt/liveradio/antena1acores80a/playlist.m3u8
Radio Nova Era	国际频道	https://centova.radio.com.pt/proxy/478?mp=/stream
radio orbital	国际频道	https://centova.radio.com.pt/proxy/401?mp=/stream
novecinco3cinco	国际频道	https://centova.radio.com.pt/proxy/522?mp=/stream&1715267171
Radio Party - Kana G owny	国际频道	https://s2.radioparty.pl:8015/stream?nocache=4171
Radio Eska - Wroc aw	国际频道	http://ic2.smcdn.pl/2180-1.mp3
ESKA GORACA 100	国际频道	http://ic1.smcdn.pl/6120-1.mp3
VOX FM Polska	国际频道	https://ic2.smcdn.pl/3990-1.mp3
Radioparty.pl House Party	国际频道	http://house.radioparty.pl:8010/
RMF FM	国际频道	http://31.192.216.8/rmf_fm
RMF Classic	国际频道	http://31.192.216.8/RMFCLASSIC48
Radioparty.pl Vocal Trance	国际频道	http://s2.radioparty.pl:8025/vocaltrance
Radioparty.pl	国际频道	http://s7.radioparty.pl:8000/
Radioparty.pl Dj Mixes Party	国际频道	http://djmixes.radioparty.pl:8035/
Radio Z ote Przeboje Wroc aw	国际频道	https://radiostream.pl/tuba9-1.mp3
Zloteprzeboje	国际频道	https://radiostream.pl/tuba8904-1.mp3
radio z ote przeboje	国际频道	http://radiostream.pl/tuba8928-1.mp3
RMF Dance	国际频道	http://31.192.216.10/DANCE
Polskie Radio Katowice	国际频道	http://stream4.nadaje.com:9212/radiokatowice
Z ote Przeboje Poznan	国际频道	http://radiostream.pl/tuba8926-1.mp3
Radio 357	国际频道	https://n-11-26.dcs.redcdn.pl/sc/o2/radio357/live/radio357_pr.livx?preroll=0
Radio Treby	国际频道	http://streaming.943.se/treby878
Dansbandskanalen.se*	国际频道	https://stream.dbmedia.se/dbkMP3
Guldkanalen Malmo/Lund	国际频道	http://stream.dbmedia.se/gk96
Northern Metal Radio Extreme	国际频道	https://s2.free-shoutcast.com/stream/18092
Pirate Rock Vastkustens basta rock	国际频道	http://stream.piraterock.se:8101/webradio
Tube Tamil FM Radio ...	国际频道	http://s2.voscast.com:12084/;stream1619441439791/1
NRK P1 Troms	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p1_dk3_aac_h
Radio Nova	国际频道	http://stream.radionova.no/mp3
Nrk P1 Stor-Oslo	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p1_mp3_h
NRK P1 Innlandet	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p1_dk14_mp3_h
NRK P3	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p3_mp3_h
NRK P1 Buskerud	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p1_dk13_aac_h
Radio Latin-Amerika	国际频道	https://stream.radiolatinamerika.no/latam_hq
NRK P2 aac_h	国际频道	https://cdn0-47115-liveicecast0.dna.contentdelivery.net/p2_aac_h
Radio Solo	国际频道	https://radioserver.dk/solo
Radio M	国际频道	https://radioserver.dk/radiom
Always Elvis Radio	国际频道	http://radioserver.dk/alwayselvisradio
DR P4 K benhavn	国际频道	http://live-icy.dr.dk/A/A08H.mp3
DR P4 Syd	国际频道	https://drliveradio1.akamaized.net/hls/live/2097651/p4syd/masterab.m3u8
DR P4 Midt-Vest	国际频道	https://drliveradio1.akamaized.net/hls/live/2097651/p4midtvest/masterab.m3u8
DR P1	国际频道	http://live-icy.gss.dr.dk/A/A03H.mp3
Classic Rock Danmark	国际频道	https://netradio.classicfm.dk/classicrock
Country 108	国际频道	https://icepool.silvacast.com/COUNTRY108.mp3
ANR	国际频道	http://stream.anr.dk/anr
Limfjord Plus Slager	国际频道	http://media.limfjordnetradio.dk/plusslager128
Radio Limfjord	国际频道	http://media.limfjordnetradio.dk/limfjord128
Radio Haderslev	国际频道	http://media.wlmm.dk/radiohaderslevmp3
Skala FM	国际频道	http://webradio.skala.fm/kolding
Classic.fm	国际频道	http://netradio.classicfm.dk/cla8d
Globus Guld Jul	国际频道	https://stream.probroadcast.dk/guldjul
100% Kim Larsen	国际频道	http://stream2.wlmm.dk/kimlarsenmp3
DR P8 JAZZ	国际频道	https://drliveradio2.akamaized.net/hls/live/2118698/p8/masterab.m3u8
Sea FM Radio	国际频道	http://s3.myradiostream.com:4976/;
Rondo Classic Klasu	国际频道	https://iradio.fi/klasu.flac
Loop	国际频道	https://aud-stream-loop.nm-elemental.nelonenmedia.fi/playlist-256000.m3u8
HitMix	国际频道	https://aud-stream-hitmix.nm-elemental.nelonenmedia.fi/playlist-256000.m3u8
Radio Rock	国际频道	https://aud-stream-radiorock.nm-elemental.nelonenmedia.fi/playlist.m3u8
Radio Suomipop	国际频道	https://aud-stream-suomipop.nm-elemental.nelonenmedia.fi/playlist.m3u8?rp_source=1
Aito Iskelma	国际频道	https://aud-stream-aitoiskelma.nm-elemental.nelonenmedia.fi/playlist-256000.m3u8
YLE Radio Suomi Hameenlinna	国际频道	https://icecast.live.yle.fi/radio/YleHameenlinna/icecast.audio
Yle Vega Osterbotten	国际频道	https://icecast.live.yle.fi/radio/YleVegaOsterbotten/icecast.audio
Rondo Classic Klasu Pro	国际频道	https://iradio.fi/klasupro.flac
Christmas FM Non-stop!	国际频道	https://xmas-node1.zip.wf/live.aac
Yle Klassinen	国际频道	https://icecast.live.yle.fi/radio/YleKlassinen/icecast.audio
Yle Radio Suomi Kajaani	国际频道	https://yleradiolive5.akamaized.net/hls/live/20000882/ylers-kajaani/256/variant.m3u8
Kantriradio	国际频道	https://aud-stream-kantriradio.nm-elemental.nelonenmedia.fi/playlist-256000.m3u8
Rouhea Joulu	国际频道	https://aud-stream-jouluradio06.nm-elemental.nelonenmedia.fi/master.m3u8
Jouluradio	国际频道	https://aud-stream-jouluradio01.nm-elemental.nelonenmedia.fi/master.m3u8
Yle radio Vega Ostnyland	国际频道	https://icecast.live.yle.fi/radio/YleVegaOstnyland/icecast.audio
Karjalainen Syke	国际频道	https://radio.diks.fi/karjalainensyke
Radio City Kiekkoradio	国际频道	https://wr2.downtime.fi/kiekko.mp3
Groove FM	国际频道	https://aud-stream-groove.nm-elemental.nelonenmedia.fi/playlist.m3u8
Radio Santa Claus	国际频道	https://streaming.radiostreamlive.com/radiosantaclaus_devices
Classic Hits	国际频道	https://aud-stream-classichits.nm-elemental.nelonenmedia.fi/playlist-256000.m3u8
Future Garage	国际频道	http://79.120.39.202:8000/futuregarage
Radio Caprice - Dub Techno	国际频道	http://79.120.39.202:8000/dubtechno
комерсант 93.6 Moscow	国际频道	http://kommersant77.hostingradio.ru:8016/kommersant64.mp3
Русскии Рок - Russian Rock	国际频道	http://rock.volna.top/RusRock
Deep s...	国际频道	http://188.40.109.122:8000/ices3
Радио "Комсомольская Правда" | КП...	国际频道	http://kpradio.hostingradio.ru:8000/russia.radiokp128.mp3
РЕТРО ХИТ - RETRO HIT	国际频道	http://retro.volna.top/Retro
Радио Русские Песни	国际频道	http://listen.rusongs.ru/ru-mp3-128
Радио Советская эстрада	国际频道	https://evcast.mediacp.eu:2075/stream
Enigmatic 3 - Magnetic Chillout	国际频道	http://radio.enigmatic.su:8050/radio
Шансон Радио	国际频道	http://chanson.hostingradio.ru:8041/chanson128.mp3
Show Radyo	国际频道	http://showradyo.radyotvonline.net/showradyoaac/
Radyo Voyage	国际频道	http://voyagewmp.radyotvonline.com/;stream.mp3
baba radyo	国际频道	http://officialbabaradyo.radyotvonline.net/babaofficial
TurkuRadyo	国际频道	https://yayin.turkhosted.com/4591/stream
Akra FM	国际频道	https://d3r5bwwuab2v60.cloudfront.net/akracanli2/_definst_/livestream_aac/playlist.m3u8
TRT NAGME	国际频道	https://tv-trtmuzik.medya.trt.com.tr/master_720.m3u8
Radyo 45'lik	国际频道	http://stream.radyo45lik.com:4545/
Radio Ava Turkiye	国际频道	http://play.markaradyo.com:8002/stream
Park Fm	国际频道	http://yayin.netradyom.com:8050/PARKFM/
Havin FM	国际频道	http://yayin6.radyohizmeti.com:7050/;stream.mp3
90lar turkey	国际频道	http://37.247.98.8/stream/166/
KRAL POP ALTERNATIF 2	国际频道	https://ssldyg.radyotvonline.com/smil/smil:kralpop.smil/playlist.m3u8
Alem Fm	国际频道	https://turkmedya.radyotvonline.net/alemfmaac
Kafa Radyo	国际频道	https://radyofitrat.radyotvonline.net/
sky news arabia radio	国际频道	https://stream.skynewsarabia.com/hls/sna.m3u8
Sky Arabia News TV	国际频道	http://stream.skynewsarabia.com/hls/sna_720.m3u8
Quran Radio From Sharjah	国际频道	https://l3.itworkscdn.net/smcquranlive/quranradiolive/icecast.audio
Radio Maria Middle East	国际频道	http://dreamsiteradiocp2.com/proxy/rmphilippine?mp=/stream?ver=748140
Hector	国际频道	http://193.70.34.27:20330/groovy
Rotana FM	国际频道	http://philae.shoutca.st:8250/stream
MBC FM	国际频道	https://radio-mbcfm.mbc.net/radio-mbcfm_1.m3u8
Panorama FM	国际频道	https://radio-panoramafm.mbc.net/radio-panoramafm_1.m3u8
阿拉伯语台1	国际频道	https://www.al-badr.net/download/esound/choroohat/abuzaid_alkirawani/001.mp3
Al Arabiya FM	国际频道	https://fm.alarabiya.net/fm/myStream/playlist.m3u8
MBC Loud	国际频道	https://radio-loud-fm.mbc.net/radio-loud-fm.m3u8
阿拉伯语台2	国际频道	https://qurango.net/radio/ali_alhuthaifi_qalon
HOUB Radio	国际频道	http://nap.casthost.net:8028/stream
Radios	国际频道	http://gb25.streamgates.net/radios-audio/100Workout/icecast.audio
Radios 100FM - 100% Oldies	国际频道	http://gb25.streamgates.net/radios-audio/100Oldies/icecast.audio
100fm - 100% Movies	国际频道	http://gb25.streamgates.net/radios-audio/100Movies/icecast.audio
Galei Zahal	国际频道	http://glzwizzlv.bynetcdn.com/glz_mp3
Galgalatz	国际频道	https://glzwizzlv.bynetcdn.com/glglz_mp3?awCollectionId=misc&awEpisodeId=glglz
101fm radio jerusalem	国际频道	https://radio.streamgates.net/stream/101fm
Glglz	国际频道	http://glzwizzlv.bynetcdn.com/glglz_mp3
Radio Sahar	国际频道	https://live.ecast.co.il/stream/sahar/stream
Radios 100FM - 100% Classic	国际频道	https://gb25.streamgates.net/radios-audio/100Classic/playlist.m3u8
Radios 100FM - 100% Workout	国际频道	https://gb25.streamgates.net/radios-audio/100Workout/playlist.m3u8
Radios 100FM - 100% Selfie	国际频道	https://gb25.streamgates.net/radios-audio/100Selfie/playlist.m3u8
Radios 100FM - 100% World Music	国际频道	https://gb25.streamgates.net/radios-audio/100World/playlist.m3u8
Radios 100FM - 100% Legends	国际频道	https://gb25.streamgates.net/radios-audio/100Legends/playlist.m3u8
Radio Love Soft Romantic	国际频道	https://liveradio.co.il:9000/stream
Radios 100FM - 100% Movies	国际频道	https://gb25.streamgates.net/radios-audio/100Movies/playlist.m3u8
Radios 100FM - 100% Love	国际频道	https://gb25.streamgates.net/radios-audio/100Love/playlist.m3u8
Radios 100FM - 100% Hits	国际频道	https://gb25.streamgates.net/radios-audio/100Hits/playlist.m3u8
Radios 100FM - 100% Classic Rock	国际频道	https://gb25.streamgates.net/radios-audio/100ClassicRock/playlist.m3u8
Radios 100FM - 100% Blues	国际频道	https://gb25.streamgates.net/radios-audio/100Blues/playlist.m3u8
Noshmim Mizrahit	国际频道	http://www.rs.mizrahit.fm:7777/
Radios 100FM - 100% Nostalgia	国际频道	https://gb25.streamgates.net/radios-audio/100Nostalgia/playlist.m3u8
Bosveld Stereo	国际频道	http://capeant.antfarm.co.za:8000/Bosveld
Express-FM Digital	国际频道	http://198.7.59.28:34235/stream
Izwi LoMzansi	国际频道	https://streaming.fabrik.fm/izwi/echocast/audio/index.m3u8
Inanda FM	国际频道	https://streaming.fabrik.fm/inandafm/echocast/audio/low/index.m3u8?session_id=F7QhCzr5lwhLx6D&device_id=gCWDK0co
Gagasi FM	国际频道	https://streaming.fabrik.fm/gagasi/echocast/audio/low/index.m3u8
Heart FM	国际频道	https://streaming.fabrik.fm/heartfm/echocast/audio/low/index.m3u8
Jozi FM	国际频道	https://edge.iono.fm/xice/51_high.aac
Pretoria FM	国际频道	https://edge.iono.fm/xice/362_medium.aac?ref=https%3A%2F%2Fwww.pretoriafm.co.za%2F
Rainbow FM	国际频道	https://edge.iono.fm/xice/237_low.aac
StarFM	国际频道	https://edge.iono.fm/xice/112_medium.aac
Loca FM	国际频道	https://s3.we4stream.com:2020/stream/locafm
Hot 102.7 FM Rock	国际频道	https://edge.iono.fm/xice/303_high.aac
GrootFM	国际频道	https://edge.iono.fm/xice/330_medium.aac
O & 97 FM Bloemfontein	国际频道	http://edge.iono.fm/xice/ofm_live_medium.aac
uMgungundlovu	国际频道	https://streaming.fabrik.fm/umgungundlovufm/echocast/audio/low/index.m3u8
Bok Radio	国际频道	https://bokradio.highquality.radiostream.co.za/
Magic 828	国际频道	https://streaming.fabrik.fm/magic828/echocast/audio/high/index.m3u8?
Fine Music Radio	国际频道	http://edge.iono.fm/xhls/fmr_live_medium.m3u8
Algoa FM	国际频道	http://edge.iono.fm/xice/54_high.mp3
Classic	国际频道	http://edge.iono.fm/xice/49_medium.aac?p=embed
KAYA	国际频道	http://edge.iono.fm/xhls/82_high.m3u8
AFROBEATS FM	国际频道	https://audio.afrobeatsfm.com:8443/;
RISE FM	国际频道	https://edge.iono.fm/xice/73_medium.aac?ref=https%3A%2F%2Frisefm.co.za%2F&adToken=
Power 98.7	国际频道	https://edge.iono.fm/xice/65_medium.aac
Kaya FM	国际频道	https://edge.iono.fm/xice/82_medium.aac
Maquina do Tempo	国际频道	http://servidor28.brlogic.com:8032/live
Radio Bossa Nova Brazil	国际频道	http://54.38.43.201:8009/stream-128kmp3-BossaNovaBrazil
Radio Flashback Fm	国际频道	http://hd.matutos.com.br:8008/;stream.mp3
MGT FORRO	国际频道	https://cast.mgtradio.net/radio/8050/aac
Bossa Jazz Brasil	国际频道	https://centova5.transmissaodigital.com:20104/live
GOLD CLASSIC	国际频道	https://centova2.svdns.com.br:20009/stream
RADIO LIGA SAMBA	国际频道	http://srv1.braudio.com.br:7308/;stream.nsv
Oldies Internet Radio	国际频道	http://162.244.81.98:8140/listen
CAPITAL DANCE: The UK's Official D...	国际频道	https://media-ssl.musicradio.com/CapitalDance
HEART UK: Turn up the feel good! -...	国际频道	https://media-ssl.musicradio.com/HeartUK
105.1 Millenium Bella Musica - 105...	国际频道	https://stream.promomedios.com:8006/stream
The Musical Box Radio	国际频道	http://albireo.shoutca.st:9740/stream
88.9 FM Radio Light	国际频道	http://streamall.alsolnet.com/radiolightfm
Vale 97.1	国际频道	http://vale.stweb.tv:1935/vale/live/playlist.m3u8
Radio Sol	国际频道	http://us9.maindigitalstream.com:7389/stream/;
RADIO EL LOA	国际频道	http://us9.maindigitalstream.com:7258/stream
Radio Nuevo Mundo	国际频道	http://190.82.105.90:8012/;
Radio Club 80 Trance FLAC	国际频道	https://stream.radioclub80.cl:8052/trance80.flac
RADIO MARIA CHILE	国际频道	http://dreamsiteradiocp.com:8066/stream
13C	国际频道	https://us-b4-p-e-qg12-audio.cdn.mdstrm.com/live-audio-aw/5c915497c6fd7c085b29169d/playlist.m3u8
Radio Fernanda	国际频道	https://azura.servercast.com.br/listen/radio_fernanda/radio.mp3
Estrella Estereo	国际频道	http://68.233.236.92:8006/;
Cartago Stereo Colombia	国际频道	http://51.15.160.78:8584/stream
Barranquilla Estereo	国际频道	http://radio.yaservers.com:8197/;stream.mp3
Abaco Libros y Cafe Radio	国际频道	http://radio30.virtualtronics.com:8638/;
Radionica RTVC	国际频道	http://shoutcast.rtvc.gov.co:8010/;
Radio Nacional de Colombia	国际频道	http://shoutcast.rtvc.gov.co:8000/;
123 Vallenato	国际频道	http://radiolatina.info:7087/;
ALR Jazz Radio	国际频道	https://radio30.virtualtronics.com/proxy/abaco?mp=/stream/
Colombia Crossover	国际频道	https://radio35.virtualtronics.com/proxy/colombiacrossover?mp=/;
Brutal	国际频道	https://streamingmediaradio.live/8086/stream
Radio Romania Actualitati	国际频道	http://89.238.227.6:8006/;
Iran On Air	国际频道	http://ice41.securenetsystems.net/KIRN
阿拉伯语台3	国际频道	http://procyon.shoutca.st:8488/index
Alseraj Radio Quran	国际频道	http://192.99.170.8:5550/stream
MFM RADIO	国际频道	https://a5.asurahosting.com:7980/radio.mp3
Tes3enat FM	国际频道	http://178.33.135.244:20095/;?DIST=TuneIn&TGT=TuneIn&maxServers=2&partnertok=eyJhbGciOiJIUzI1NiIsImtpZCI6InR1bmVpbiIsInR5cCI6IkpXVCJ9.eyJ0cnVzdGVkX3BhcnRuZXIiOnRydWUsImlhdCI6MTYzNjA1OTE3OCwiaXNzIjoidGlzcnYifQ.Me0snc2PBcQhvlzte9L7zQxa-IHgNinhu3XdNJ6_Xa8
Радио НВ	国际频道	http://91.218.212.84:8000/radionv.mp3
Akaboozi	国际频道	http://162.244.80.52:8732/stream
Pakistan	国际频道	http://162.244.80.118:4900/;stream.mp3
阿拉伯语台4	国际频道	https://qurango.net/radio/yasser_aldosari
Radio Tunisie Nationale	国际频道	http://rtstream.tanitweb.com/nationale
Quran Radio - Abdulba...	国际频道	https://radio.mp3islam.com/listen/abdulbasit/radio.mp3
RADIO MARIA BURUNDI	国际频道	http://dreamsiteradiocp.com:8058/stream
Radio Sarcheshme	国际频道	http://sarcheshmeh.icdndhcp.com:18452/stream
阿拉伯语台5	国际频道	https://qurango.net/radio/mishary_alafasi
RADIO MARIA DEM.REP. CONGO	国际频道	http://dreamsiteradiocp.com:8116/stream
90s FM	国际频道	https://fastcast4u.com/player/prontofm/?pl=vlc&c=0
109.0 FM Christmas Kids	国际频道	http://stream.dar.fm/97821
Quran Radio - Muhamma...	国际频道	https://radio.mp3islam.com/listen/minshawi/radio.mp3
Radio Navahang	国际频道	https://navairan.com/;stream.nsv
FM 阿拉伯语台	国际频道	http://usa6.fastcast4u.com:5109/live
Abdulrasheed Soufi	国际频道	https://qurango.net/radio/abdulrasheed_soufi_assosi.mp3
3	国际频道	https://a7.asurahosting.com:8160/radio.mp3
Mosaique FM	国际频道	http://radio.mosaiquefm.net:8000/mosalive
Radiowayak	国际频道	https://work.radiowayak.org/listen/live/live.mp3
InterSpace Sound System	国际频道	https://radio.interspacemusic.com/stream.mp3
Radio ROCKS Kyiv 103.6FM HD	国际频道	https://online.radioroks.ua/RadioROKS_HD
Hum	国际频道	https://server.mediacast4u.stream/8002/stream
Yabiladi Chaabi Maroc	国际频道	https://radio.yabiladi.com:8102/;stream.mp3
Araz	国际频道	http://s39.myradiostream.com/5458/listen.mp3
阿拉伯语台7	国际频道	https://qurango.net/radio/mahmoud_khalil_alhussary
Jawhara FM	国际频道	http://streaming2.toutech.net:8000/jawharafm
Country Radio	国际频道	http://icecast2.play.cz:8000/country128aac
DIGI FM	国际频道	http://edge76.rdsnet.ro:84/digifm/digifm.mp3
Extra FM	国际频道	http://streams.extrafm.hr:8110/;
阿拉伯语台8	国际频道	https://live-hls-audio-web-aja.getaj.net/VOICE-AJA/01.m3u8
SHA3BY FM	国际频道	https://radio95.radioca.st/;
Best Pro Electronic	国际频道	https://az1.sednastream.com/radio/8150/Live?1582297952
KnOOz FM	国际频道	http://streaming.knoozfm.net:8000/knoozfm
RTS 92.5 RSI	国际频道	https://10gb1.acangroup.org:8000/rsi
parsa	国际频道	http://parsa.icdndhcp.com:18000/stream
Energy NRJ Bulgaria	国际频道	http://play.global.audio/nrj128
On Sport FM	国际频道	https://carina.streamerr.co:2020/stream/OnSportFM
Radio 1 - Budapest	国际频道	http://icast.connectmedia.hu/5201/live.mp3
Faz	国际频道	http://www.radiofaaz.com:8000/radiofaaz
Kiss	国际频道	http://online.kissfm.ua/KissFM
Kiss Radio - 128MP3	国际频道	https://icecast1.play.cz/kissdelta128.mp3
世界华声	国际频道	https://sk.cri.cn/hxfh.m3u8
China Plus Radio台	国际频道	https://sk.cri.cn/am846.m3u8
CRI海峡飞虹	国际频道	http://sk.cri.cn/hxfh.m3u8
亚洲电台	国际频道	https://n06-us2.rcs.revma.com/e0tdah74hv8uv?rj-ttl=5&rj-tok=AAABoZwhPgEA4A0G-XbvNDQFKg
REPLAY NEWS 中文台	国际频道	https://replaynewszh.ice.infomaniak.ch/replaynewszh-128.mp3
Chinese Music World	国际频道	http://radio.chinesemusicworld.com/chinesemusic.ogg
南海之声	国际频道	https://sk.cri.cn/nhzs.m3u8
AC878 澳洲华语FM电台	国际频道	https://stream4.rcast.net/71937/#?.mp3
美国之音	国际频道	https://voa-ingest.akamaized.net/hls/live/2035206/151_124L/playlist.m3u8
日本NHK	国际频道	https://masterpl.hls.nhkworld.jp/hls/r1/live/master.m3u8
法国国际广播电台	国际频道	https://rfienchinois64k.ice.infomaniak.ch/rfienchinois-64.mp3
澳大利亚SBS	国际频道	https://sbs-hls.streamguys1.com/hls/sbs1/playlist.m3u8
越南之声91.0交通广播	国际频道	https://play.vovgiaothong.vn/live/gthn/playlist.m3u8
土耳其之声	国际频道	https://radio-trtvoteast.medya.trt.com.tr/master.m3u8
海峡之声广播电台	国际频道	https://lhttp.qtfm.cn/live/1744/64k.mp3
华语经典广播	国际频道	https://lhttp.qtfm.cn/live/5022308/64k.mp3
WKDM 纽约华语广播国语台	国际频道	https://video1.getstreamhosting.com:8292/stream?.mp3
华语 HITS 1	国际频道	https://das-edge11-live365-dal03.cdnstream.com/a57743_2
华语 HITS 2	国际频道	https://das-edge14-live365-dal02.cdnstream.com/a57743_2
WORLD RADIO-4	国际频道	https://nhkworld-radio.nhkworld.jp/hls/live/nhkworld-radio-media13/index.m3u8
日本NHK RADIO-2	国际频道	https://nhkworld-radio.nhkworld.jp/hls/live/nhkworld-radio-media11/index.m3u8
日本NHK RADIO 3	国际频道	http://shoutcast.wrn.org:8025/nhk41left
经济之声	国际频道	https://ngcdn002.cnr.cn/live/jjzs/index.m3u8
华语环球广播	国际频道	https://sk.cri.cn/hyhq.m3u8
环球资讯广播	国际频道	http://sk.cri.cn/905.m3u8
泰国FM94.0电台	国际频道	http://fm94.tv5.co.th:8000/fm94ch3
新加坡958城市频道	国际频道	https://19183.live.streamtheworld.com/CAPITAL958FM_PREM.aac
新加坡YES 933电台	国际频道	https://22393.live.streamtheworld.com/YES933_PREM.aac
新加坡UFM 1003电台	国际频道	https://22283.live.streamtheworld.com/UFM_1003AAC.aac
BBC Radio 5 Live	国际频道	http://as-hls-ww-live.akamaized.net/pool_89021708/live/ww/bbc_radio_five_live/bbc_radio_five_live.isml/bbc_radio_five_live-audio%3d128000.norewind.m3u8
Radio Marca	国际频道	https://www.marca.com/radio/geoblock/getSrcApp.php?dial=Nacional&dist=radiomarcaweb
Radyo Fenomen	国际频道	https://live.radyofenomen.com/fenomen/128/icecast.audio
KCBS	国际频道	https://stream.intchoson.com/kcbs/main_stream.m3u8
国际新闻	国际频道	https://lhttp.qtfm.cn/live/20500172/64k.mp3
)STN";
