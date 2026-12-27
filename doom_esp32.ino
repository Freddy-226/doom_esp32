/*
 * ESP32 DOOM-LIKE  v2  -  tiny raycasting shooter for a 128x64 I2C OLED
 * ---------------------------------------------------------------------------------
 * Board   : ESP32 WROOM-32 DevKit ("ESP32 Dev Module")
 * Display : 1.3" OLED, 128x64, SH1106, I2C   SDA = D21, SCL = D19, VCC = 3V3
 * Input   : KY-023 joystick (VRx = D4, VRy = D15, +5V pin -> 3V3), Skyd = D23, Start = D22
 *           Optional: a PS4/PS5/Xbox controller on the PC through pad_bridge.py.
 * Library : only <Wire.h>, which comes with the ESP32 board package.
 *
 * CONTROLS
 *   Joystick        : forward / back and turn
 *   Skyd  (D23)     : shoot. Also breaks crates and cracked walls and hits switches
 *   Start (D22)     : start the game, hold = run, short press = map (pauses the game)
 *
 * WHAT IS IN THE LEVELS
 *   doors open by themselves, locked doors need the key, gates need the switches,
 *   crates and cracked walls can be shot to pieces, barrels explode, acid hurts.
 *   Floor arrows, lamps, blinking switches and the compass (top right) show the way.
 *
 * MAKE YOUR OWN LEVELS
 *   Search for LEVEL1 below. The meaning of every letter is listed right above it.
 *
 * This is an original Doom-style engine, not the real Doom.
 *
 * PACKET FORMAT (PC -> ESP32):  0xA5, fwd, strafe, turn, buttons, checksum
 *   fwd/strafe/turn : int8, -127..127 (fwd + = forward, strafe + = right, turn + = right)
 *   buttons         : bit0 fire, bit1 start, bit2 run
 *   checksum        : fwd ^ strafe ^ turn ^ buttons ^ 0x5A
 */

#include <Wire.h>

// ============================== USER SETTINGS ==============================
// The sketch picks the pins for the board selected in Tools -> Board:
//   "XIAO_ESP32C6"   -> Seeed XIAO ESP32-C6   (also any other ESP32-C6 board)
//   "ESP32 Dev Module" -> ESP32 WROOM-32 DevKit (30 pins)
// Each button: GPIO pin -> button -> GND (internal pull-up, no resistors).
// Unconnected button pins simply read "not pressed".
#if defined(CONFIG_IDF_TARGET_ESP32C6)
  // ---- Seeed XIAO ESP32-C6 ----
  // I2C is moved to D9/D10 so the display and power sit on one side of the board
  // and all six buttons on the other (see the 400-hole breadboard layout).
  // D6/D7 (UART0 TX/RX) are left free on purpose.
  #define SDA_PIN      20            // D9
  #define SCL_PIN      18            // D10
  #define BTN_UP       23            // D5  move forward
  #define BTN_DOWN     22            // D4  move back
  #define BTN_LEFT     21            // D3  turn left
  #define BTN_RIGHT     2            // D2  turn right
  #define BTN_FIRE      1            // D1  shoot
  #define BTN_START     0            // D0  start / restart, and run while held in game
  #define USE_JOYSTICK  0
  // pad_bridge.py talks to the board over the USB-C port (USB CDC), which needs
  // Tools -> USB CDC On Boot: Enabled.
  #if defined(ARDUINO_USB_CDC_ON_BOOT) && !ARDUINO_USB_CDC_ON_BOOT
    #error "Set Tools -> USB CDC On Boot -> Enabled (needed for pad_bridge.py over USB-C)"
  #endif
#else
  // ---- ESP32 WROOM-32 DevKit (30 pins) - final version ----
  // 1.3" OLED + KY-023 joystick + 2 buttons on a 400-hole breadboard.
  // The DevKit covers almost the whole width of a breadboard, so only the holes next to
  // the 3V3 side are free: everything uses pins on that side.
  // Joystick: only D4 and D15 on that side can read analog values (ADC2, fine because
  // WiFi is never started). D2 is avoided (boot pin + on-board LED).
  #define SDA_PIN      21            // D21
  #define SCL_PIN      19            // D19
  #define USE_JOYSTICK  1
  #define JOY_X_PIN     4            // D4  <- VRx (left / right = turn)
  #define JOY_Y_PIN    15            // D15 <- VRy (up / down = forward / back)
  #define JOY_SWAP_XY   0            // 1 if forward / back and turning are swapped
  #define JOY_INVERT_X  0            // 1 if turning goes the wrong way
  #define JOY_INVERT_Y  0            // 1 if forward / back is reversed
  #define BTN_UP       -1            // movement comes from the joystick
  #define BTN_DOWN     -1
  #define BTN_LEFT     -1
  #define BTN_RIGHT    -1
  #define BTN_FIRE     23            // D23  shoot
  #define BTN_START    22            // D22  start / restart, and run while held in game
#endif

// ---- display ----
#define OLED_ADDR       0x3C         // some modules use 0x3D (the sketch also tries the other one)
#define I2C_CLOCK       400000       // try 800000 for a higher frame rate
#define OLED_IS_SH1106  1            // 1 = 1.3" display (SH1106), 0 = 0.96" display (SSD1306)
#define OLED_COL_OFFSET 2            // SH1106 only: 2 is normal, try 0 if the picture is shifted sideways
#define OLED_FLIP       0            // 1 = turn the picture 180 degrees (display mounted the other way)
#define OLED_CONTRAST   0xCF         // brightness 0x00..0xFF

// ---- shades: the display has one fixed colour, so "colours" are made of dot patterns ----
#define SHADE_NEAR      16           // brightness of walls close to you, 0..16
#define SHADE_FAR       3            // brightness of walls far away, 0..16
#define SHADE_FALLOFF   1.7f         // how fast walls get darker with distance
#define SHADE_SIDE      5            // how much darker walls facing north / south are

#define SHOW_COMPASS    1            // 0 = no compass (harder)
#define GUN_X           92           // where the gun is drawn. 64 = middle, but there it hides the floor arrows
#define SERIAL_BAUD     115200       // must match pad_bridge.py
#define PAD_TIMEOUT_MS  600          // PC controller: no packet for this long -> ignored
#define USE_BUTTONS     1
// ===========================================================================

// Types used in function signatures must be declared before the Arduino-generated prototypes.
struct Art   { uint16_t mask[16], dark[16], white[16]; };
struct Input { float fwd, strafe, turn; bool fire, start, run; };
struct Hit   { float dist, u; uint8_t type, side; int8_t mx, my; };
struct Door  { int8_t x, y; bool vertical; uint8_t kind; float open; bool want; uint32_t closeT; };
struct Enemy { float x, y; int16_t hp; uint8_t state; uint32_t nextAtk, hurtT; };  // 0 idle, 1 hunting, 3 dead
struct Item  { float x, y; uint8_t type; bool on; };
struct Prop  { float x, y; uint8_t type; bool on; uint32_t fuse; };
struct Boom  { float x, y; uint32_t until; };
struct Spr   { float d, x, y; uint8_t art; float scale; bool flash, hang; };

// ---------- screen / view ----------
static const int W = 128, H = 64;
static const int VIEW_H = 56;          // 3D viewport height, rows below are the HUD
static const int HORIZON = VIEW_H / 2;
static const float WALL_SCALE = 64.0f; // wall height in pixels at distance 1.0
static const float PLANE = 0.66f;      // camera plane length (~66 deg FOV)

static uint8_t fb[W * (H / 8)];
static float zbuf[W];

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

// ============================== OLED DRIVER ==============================
static uint8_t oledAddr = OLED_ADDR;
static bool oledLost = false;          // set when the display stops answering (loose wire)
static uint8_t shown[W * (H / 8)];     // what the display shows now, so unchanged rows are skipped
static uint32_t nextFull = 0;
static bool lastInvert = false;

// Returns true if a device answers on the given I2C address.
static bool i2cProbe(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static void oledWriteCmds(const uint8_t *c, int n) {
  Wire.beginTransmission(oledAddr);
  Wire.write((uint8_t)0x00);
  Wire.write(c, n);
  if (Wire.endTransmission() != 0) oledLost = true;
}

static void oledCmd(uint8_t c) { oledWriteCmds(&c, 1); }

static void oledData(const uint8_t *d, int n) {
  while (n > 0) {
    int k = imin(n, 64);
    Wire.beginTransmission(oledAddr);
    Wire.write((uint8_t)0x40);
    Wire.write(d, k);
    if (Wire.endTransmission() != 0) oledLost = true;
    d += k;
    n -= k;
  }
}

// Sets the write position: page = row of 8 pixels, column 0..127
static void oledSeek(int page) {
#if OLED_IS_SH1106
  const uint8_t c[] = { (uint8_t)(0xB0 + page), (uint8_t)(OLED_COL_OFFSET & 0x0F), (uint8_t)(0x10 | (OLED_COL_OFFSET >> 4)) };
#else
  const uint8_t c[] = { 0x21, 0, 127, 0x22, (uint8_t)page, 7 };
#endif
  oledWriteCmds(c, sizeof(c));
}

static void oledInit() {
  static const uint8_t seq[] = {
    0xAE,                 // display off
    0xD5, 0x80,           // clock
    0xA8, 0x3F,           // 64 rows
    0xD3, 0x00,           // offset
    0x40,                 // start line
#if OLED_IS_SH1106
    0xAD, 0x8B, 0x32,     // built-in voltage converter on, 8 V (SH1106)
#else
    0x8D, 0x14,           // charge pump on (SSD1306)
    0x20, 0x00,           // horizontal addressing (SSD1306)
#endif
#if OLED_FLIP
    0xA0, 0xC0,           // rotated 180 degrees
#else
    0xA1, 0xC8,           // normal orientation, pins at the top
#endif
    0xDA, 0x12,           // COM pins
    0x81, OLED_CONTRAST,
    0xD9, 0xF1,           // precharge
    0xDB, 0x40,           // vcomh
    0xA4, 0xA6            // show memory, not inverted
  };
  oledWriteCmds(seq, sizeof(seq));
#if OLED_IS_SH1106
  // The SH1106 memory is 132 columns wide. Clear all of it, so no random dots show at the edges.
  static const uint8_t zero[33] = { 0 };
  for (int p = 0; p < 8; p++) {
    const uint8_t c[] = { (uint8_t)(0xB0 + p), 0x00, 0x10 };
    oledWriteCmds(c, sizeof(c));
    for (int i = 0; i < 4; i++) oledData(zero, 33);
  }
#endif
  oledCmd(0xAF);          // display on
  lastInvert = false;
  nextFull = 0;           // send the whole picture next time
}

static void oledInvert(bool inv) {
  if (inv == lastInvert) return;
  lastInvert = inv;
  oledCmd(inv ? 0xA7 : 0xA6);
}

// Sends the picture. Rows that did not change are skipped, but everything is sent every 2 s.
// If the display was unplugged for a moment, it is started again when it answers.
static void oledFlush() {
  static uint32_t nextTry = 0;
  uint32_t now = millis();
  if (oledLost) {
    if ((int32_t)(now - nextTry) < 0) return;
    nextTry = now + 500;
    if (!i2cProbe(oledAddr)) return;
    oledLost = false;
    oledInit();
  }
  bool full = (int32_t)(now - nextFull) >= 0;
  if (full) nextFull = now + 2000;
  for (int p = 0; p < H / 8; p++) {
    uint8_t *row = fb + p * W, *old = shown + p * W;
    if (!full && memcmp(row, old, W) == 0) continue;
    oledSeek(p);
    oledData(row, W);
    memcpy(old, row, W);
  }
}

// ============================== DRAWING ==============================
static inline void px(int x, int y, bool on) {
  if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) return;
  uint8_t m = 1 << (y & 7);
  uint8_t &b = fb[x + ((y >> 3) << 7)];
  if (on) b |= m; else b &= ~m;
}

static inline void pxXor(int x, int y) {
  if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) return;
  fb[x + ((y >> 3) << 7)] ^= 1 << (y & 7);
}

static void fillRect(int x, int y, int w, int h, bool on) {
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) px(x + i, y + j, on);
}

static void frameRect(int x, int y, int w, int h, bool on) {
  for (int i = 0; i < w; i++) { px(x + i, y, on); px(x + i, y + h - 1, on); }
  for (int j = 0; j < h; j++) { px(x, y + j, on); px(x + w - 1, y + j, on); }
}

// 3x5 font, each glyph = 5 rows x 3 bits packed as 5 octal digits (top row first, left pixel = 4)
static const uint16_t FONT[] = {
  075557, 026227, 071747, 071717, 055711, 074717, 074757, 071122, 075757, 075717,  // 0-9
  025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227, 011152,  // A-J
  055655, 044447, 057755, 065555, 025552, 065644, 025573, 065655, 034216, 072222,  // K-T
  055557, 055552, 055775, 055255, 055222, 071247,                                  // U-Z
  000700, 011244, 022202, 000002                                                   // - / ! .
};

static int glyphIndex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
  if (c >= 'a' && c <= 'z') return 10 + (c - 'a');
  switch (c) {
    case '-': return 36;
    case '/': return 37;
    case '!': return 38;
    case '.': return 39;
  }
  return -1;
}

static void drawText(int x, int y, const char *s, int scale = 1, bool on = true) {
  for (; *s; s++, x += 4 * scale) {
    int gi = glyphIndex(*s);
    if (gi < 0) continue;
    uint16_t g = FONT[gi];
    for (int r = 0; r < 5; r++) {
      int row = (g >> (3 * (4 - r))) & 7;
      for (int c = 0; c < 3; c++)
        if (row & (4 >> c)) fillRect(x + c * scale, y + r * scale, scale, scale, on);
    }
  }
}

static int textWidth(const char *s, int scale) { return (int)strlen(s) * 4 * scale - scale; }

static void drawTextCenter(int y, const char *s, int scale = 1, bool on = true) {
  drawText((W - textWidth(s, scale)) / 2, y, s, scale, on);
}

static void panel(int x, int y, int w, int h) {
  fillRect(x, y, w, h, false);
  frameRect(x, y, w, h, true);
}

// ============================== SPRITE ART ==============================
enum { ART_ENEMY = 0, ART_MEDKIT, ART_AMMO, ART_EXIT, ART_KEY, ART_BARREL, ART_PILLAR, ART_LAMP, ART_BOOM, ART_COUNT };
static Art art[ART_COUNT];

static inline bool artBit(const uint16_t *m, int r, int c) {
  if (r < 0 || r > 15 || c < 0 || c > 15) return false;
  return (m[r] >> (15 - c)) & 1;
}

static void artRect(uint16_t *a, int x0, int y0, int x1, int y1) {
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) a[y] |= (1 << (15 - x));
}

// interior of the mask becomes white (minus "dark" details), the outline stays black
static void artFinish(Art &a) {
  for (int r = 0; r < 16; r++) {
    a.white[r] = 0;
    for (int c = 0; c < 16; c++) {
      if (!artBit(a.mask, r, c)) continue;
      bool inner = artBit(a.mask, r, c - 1) && artBit(a.mask, r, c + 1) &&
                   artBit(a.mask, r - 1, c) && artBit(a.mask, r + 1, c);
      if (inner && !artBit(a.dark, r, c)) a.white[r] |= (1 << (15 - c));
    }
  }
}

static void initArt() {
  memset(art, 0, sizeof(art));

  // original little horned grunt
  static const uint16_t em[16] = { 0x2004, 0x300C, 0x1FF8, 0x3FFC, 0x3FFC, 0x3FFC, 0x1FF8, 0x0FF0,
                                   0x3FFC, 0x7FFE, 0x7FFE, 0xEFF7, 0xEFF7, 0x0FF0, 0x1C38, 0x3C3C };
  memcpy(art[ART_ENEMY].mask, em, sizeof(em));
  art[ART_ENEMY].dark[4] = 0x0660;   // eyes
  art[ART_ENEMY].dark[5] = 0x0660;
  art[ART_ENEMY].dark[7] = 0x03C0;   // mouth

  // medkit: box with cross
  artRect(art[ART_MEDKIT].mask, 2, 5, 13, 13);
  artRect(art[ART_MEDKIT].dark, 5, 8, 10, 9);
  artRect(art[ART_MEDKIT].dark, 7, 6, 8, 11);

  // ammo box with bullets
  artRect(art[ART_AMMO].mask, 3, 6, 12, 13);
  for (int x = 5; x <= 11; x += 2) artRect(art[ART_AMMO].dark, x, 8, x, 11);

  // exit door / arch
  artRect(art[ART_EXIT].mask, 2, 1, 13, 14);
  artRect(art[ART_EXIT].dark, 5, 4, 10, 14);

  // key: ring, shaft and two teeth
  artRect(art[ART_KEY].mask, 0, 3, 7, 12);
  artRect(art[ART_KEY].mask, 7, 6, 15, 9);
  artRect(art[ART_KEY].mask, 10, 9, 15, 12);
  artRect(art[ART_KEY].dark, 3, 6, 4, 9);
  artRect(art[ART_KEY].dark, 12, 10, 12, 12);

  // barrel with a danger sign
  artRect(art[ART_BARREL].mask, 3, 1, 12, 15);
  artRect(art[ART_BARREL].dark, 3, 4, 12, 4);
  artRect(art[ART_BARREL].dark, 3, 12, 12, 12);
  artRect(art[ART_BARREL].dark, 7, 6, 8, 8);
  artRect(art[ART_BARREL].dark, 7, 10, 8, 10);

  // pillar from floor to ceiling
  artRect(art[ART_PILLAR].mask, 4, 0, 11, 15);
  artRect(art[ART_PILLAR].mask, 2, 0, 13, 1);
  artRect(art[ART_PILLAR].mask, 2, 14, 13, 15);
  artRect(art[ART_PILLAR].dark, 9, 2, 10, 13);

  // hanging lamp
  artRect(art[ART_LAMP].mask, 6, 0, 9, 6);
  artRect(art[ART_LAMP].dark, 6, 0, 9, 5);
  artRect(art[ART_LAMP].mask, 3, 6, 12, 13);

  // explosion
  for (int r = 0; r < 16; r++)
    for (int c = 0; c < 16; c++) {
      int dx = 2 * c - 15, dy = 2 * r - 15, d2 = dx * dx + dy * dy;
      int lim = ((c * 7 + r * 5) % 5 < 2) ? 225 : 130;
      if (d2 <= lim) art[ART_BOOM].mask[r] |= (1 << (15 - c));
      if (d2 > 60 && d2 <= lim && ((r + c) & 1)) art[ART_BOOM].dark[r] |= (1 << (15 - c));
    }

  for (int i = 0; i < ART_COUNT; i++) artFinish(art[i]);
}

// ============================== LEVELS ==============================
// Draw your own level with these letters. Every level is 24 wide and 16 high,
// and the outer edge must be solid wall.
//   # brick wall     % panel wall     & rock wall      . floor
//   W cracked wall (shoot it or blow it up)            C crate (two shots)
//   D door (opens by itself)   L locked door (key)     G gate (opens when all S are used)
//   S switch in a wall (walk up to it or shoot it)     K key
//   > < ^ v  arrow on the floor                        T hanging lamp
//   ~ acid           B barrel         O pillar
//   P player start   E enemy          A ammo   H medkit   X exit
static const int MW = 24, MH = 16;
static const char *const LEVEL1[MH] = {
  "########################",
  "#..T...#.........#.....#",
  "#P.>>..D..C...E..#..K..#",
  "#......#..C......#.....#",
  "#..CC..#....O..>.D..E..#",
  "#..A...#.........#.....#",
  "########.H..v..C.#######",
  "########%%%%L%%%%#######",
  "#.A..C......v..........#",
  "#.E..C.....O.O.....E...#",
  "#....#..............T..#",
  "#%%W%#..>..>..>..>..v..#",
  "#.H.A%%%%%%%%%%%%%%%D%%#",
  "#.A..#......E.......v..#",
  "#....#TX...<...<...<...#",
  "########################"
};
static const char *const LEVEL2[MH] = {
  "&&&&&&&&&&&&&&&&&&&&&&&&",
  "&P..&.......&..........&",
  "&...&..~~~..&..B...E...&",
  "&.v.&..~~~.>D..B....T..&",
  "&.>.D.>.>.>.&......>...S",
  "&.H.&..~~~..&..E...C.A.&",
  "&&&&&..~~~..&&&&&W&&&&&&",
  "&&&&&...v.T.&..H.A.&.T.&",
  "&&&&&&&&G&&&&......&.X.&",
  "&......v....&&&&&&&&...&",
  "&.E..B.~~.C.&...E..&...&",
  "&..~~~.~..C>D>.....&.^.&",
  "&..~A~.~..C.&..B..>D>^.&",
  "&..~~~.~~.C.&..B...&...&",
  "&.......E...&.A..H.&...&",
  "&&&&&&&&&&&&&&&&&&&&&&&&"
};
static const char *const LEVEL3[MH] = {
  "%%%%%%%%%%%%%%%%%%%%%%%%",
  "%P...%.....E.....%..K..%",
  "%.T..%..O.....O..%.~~~.%",
  "%..>.D.>.........D^.~..%",
  "%....%..O..B..O..%.~~~.%",
  "%.A..%.....v.....%..E..%",
  "%%%%%%%%%%%D%%%%%%%%%%%%",
  "%..A..%.........%...A..%",
  "S.<...D.<..T..>.D..>...S",
  "%..E..%.........%...E..%",
  "%.H...%....v....%..CC..%",
  "%%%%%%%%%%%G%%%%%%%%%W%%",
  "%...%..~~..v.~~..E%.A..%",
  "%.X.L.<.<..<...T..%.H..%",
  "%.T.%..~~.E..~~..A%..A.%",
  "%%%%%%%%%%%%%%%%%%%%%%%%"
};
static const char *const *const LEVELS[] = { LEVEL1, LEVEL2, LEVEL3 };
static const char *const LEVEL_NAMES[] = { "THE FACTORY", "THE SEWER", "THE CORE" };
static const int NLEVELS = 3;

// ============================== INPUT ==============================
static Input padIn = { 0, 0, 0, false, false, false };
static uint32_t lastPktMs = 0;
static bool everGotPacket = false;

static float unpackAxis(uint8_t b) {
  float f = (int8_t)b / 127.0f;
  return f > 1.0f ? 1.0f : (f < -1.0f ? -1.0f : f);
}

// Reads whatever bytes arrived on the UART and decodes 6-byte packets (self-resynchronising).
static void pollSerial(uint32_t now) {
  static uint8_t buf[6];
  static uint8_t n = 0;
  while (Serial.available()) {
    uint8_t b = (uint8_t)Serial.read();
    if (n == 0 && b != 0xA5) continue;
    buf[n++] = b;
    if (n < 6) continue;
    if ((uint8_t)(buf[1] ^ buf[2] ^ buf[3] ^ buf[4] ^ 0x5A) == buf[5]) {
      padIn.fwd = unpackAxis(buf[1]);
      padIn.strafe = unpackAxis(buf[2]);
      padIn.turn = unpackAxis(buf[3]);
      padIn.fire = buf[4] & 1;
      padIn.start = buf[4] & 2;
      padIn.run = buf[4] & 4;
      lastPktMs = now;
      everGotPacket = true;
      n = 0;
    } else {
      // bad packet: drop up to the next possible header byte and keep what follows
      uint8_t i = 1;
      while (i < 6 && buf[i] != 0xA5) i++;
      n = 6 - i;
      memmove(buf, buf + i, n);
    }
  }
}

static bool padConnected(uint32_t now) {
  return everGotPacket && (now - lastPktMs) < PAD_TIMEOUT_MS;
}

// ---------- optional local buttons and joystick ----------
// A pin set to -1 is not used.
static bool buttonsUsed = USE_JOYSTICK;  // with a joystick the game never waits for the PC

#if USE_BUTTONS
static const int8_t BTN_PINS[] = { BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_FIRE, BTN_START };

static void initButtons() {
  for (int8_t p : BTN_PINS) if (p >= 0) pinMode(p, INPUT_PULLUP);
}

static inline bool btn(int8_t pin) { return pin >= 0 && digitalRead(pin) == LOW; }

// Merges the buttons into the input (buttons win over the analog axes when pressed).
static bool startHeld = false;       // the Start button on the box itself (not the PC controller)
static void readButtons(Input &in) {
  startHeld = btn(BTN_START);
  bool up = btn(BTN_UP), dn = btn(BTN_DOWN), lf = btn(BTN_LEFT), rt = btn(BTN_RIGHT);
  bool fi = btn(BTN_FIRE), st = btn(BTN_START);
  if (up || dn || lf || rt || fi || st) buttonsUsed = true;
  if (up != dn) in.fwd = up ? 1.0f : -1.0f;
  if (lf != rt) in.turn = rt ? 1.0f : -1.0f;
  in.fire  = in.fire  || fi;
  in.start = in.start || st;
  in.run   = in.run   || st;
}
#else
static bool startHeld = false;
static void initButtons() {}
static void readButtons(Input &) {}
#endif

#if USE_JOYSTICK
// KY-023: two 10k potentiometers powered from 3V3, so VRx / VRy swing 0..3.3 V.
static int joyCx = 2048, joyCy = 2048;     // rest position, measured at start-up

static int readAvg(int pin) {
  long sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(pin);
  return (int)(sum / 8);
}

static void initJoystick() {
  analogReadResolution(12);                // 0..4095
  delay(20);
  joyCx = readAvg(JOY_X_PIN);              // keep the stick still while the ESP32 starts
  joyCy = readAvg(JOY_Y_PIN);
}

// Raw reading -> -1..1 with a dead zone around the rest position.
static float joyAxis(int v, int center) {
  const float DEAD = 0.18f;
  float span = (v >= center) ? (float)(4095 - center) : (float)center;
  if (span < 200.0f) return 0.0f;           // joystick missing or not powered
  float f = (float)(v - center) / span;
  float a = fabsf(f);
  if (a < DEAD) return 0.0f;
  a = (a - DEAD) / (1.0f - DEAD);
  if (a > 1.0f) a = 1.0f;
  return f < 0 ? -a : a;
}

static void readJoystick(Input &in) {
  float x = joyAxis(readAvg(JOY_X_PIN), joyCx);
  float y = joyAxis(readAvg(JOY_Y_PIN), joyCy);
  if (JOY_SWAP_XY) { float t = x; x = y; y = t; }
  if (JOY_INVERT_X) x = -x;
  if (!JOY_INVERT_Y) y = -y;               // set JOY_INVERT_Y 1 if forward / back is reversed
  if (x != 0.0f || y != 0.0f) buttonsUsed = true;
  if (fabsf(x) > fabsf(in.turn)) in.turn = x;
  if (fabsf(y) > fabsf(in.fwd))  in.fwd  = y;
}
#else
static void initJoystick() {}
static void readJoystick(Input &) {}
#endif

// ============================== GAME STATE ==============================
// Cell types. Everything from T_BRICK up blocks the way (doors only while they are closed).
enum { T_FLOOR = 0, T_BRICK, T_PANEL, T_ROCK, T_CRACK, T_CRATE, T_SWITCH, T_SWITCH_ON, T_DOOR };
enum { F_NONE = 0, F_ACID, F_EAST, F_WEST, F_NORTH, F_SOUTH };       // floor markings
enum { DOOR_AUTO = 0, DOOR_LOCKED, DOOR_GATE };
enum { IT_MED = 0, IT_AMMO, IT_EXIT, IT_KEY };
enum { PR_BARREL = 0, PR_PILLAR, PR_LAMP };
enum { OBJ_NONE = 0, OBJ_KEY, OBJ_SWITCH, OBJ_EXIT };

static uint8_t gmap[MH][MW], fmap_[MH][MW], cellHp[MH][MW];
static bool    seen[MH][MW];                 // shown on the map
static const int MAXE = 16, MAXI = 28, MAXP = 20, MAXD = 10, MAXB = 4;
static Enemy en[MAXE];
static Item  items[MAXI];
static Prop  props[MAXP];
static Door  doors[MAXD];
static Boom  booms[MAXB];
static int ne = 0, ni = 0, np = 0, nd = 0;

static float posX, posY, ang, dirX, dirY, planeX, planeY;
static int hp, ammo, level, killsLvl, killsTotal;
static int ammoStart, killsStart;            // values when the level began, used after dying
static bool hasKey;
static int swOn, swTotal;
static float bobPh = 0, bobAmp = 0;
static uint32_t nextShot = 0, flashUntil = 0, hurtUntil = 0, stateT = 0, msgUntil = 0, nextAcid = 0;
static char msgBuf[24];

// compass
static int  objective = OBJ_NONE, objShown = OBJ_NONE;
static bool navOk = false;
static float navX, navY;                     // the point the compass shows
static int  goalX, goalY;                    // the target cell, blinks on the map
static uint32_t nextNav = 0;

enum { ST_TITLE, ST_INTRO, ST_PLAY, ST_MAP, ST_DEAD, ST_LEVELDONE, ST_WIN };
static int state = ST_TITLE;

static void setMsg(const char *m, uint32_t ms) {
  strncpy(msgBuf, m, sizeof(msgBuf) - 1);
  msgBuf[sizeof(msgBuf) - 1] = 0;
  msgUntil = millis() + ms;
}

static void setAngle(float a) {
  ang = a;
  dirX = cosf(a); dirY = sinf(a);
  planeX = -dirY * PLANE; planeY = dirX * PLANE;
}

static bool isSolidWall(int x, int y) {
  if (x < 0 || y < 0 || x >= MW || y >= MH) return true;
  char c = LEVELS[level][y][x];
  return c == '#' || c == '%' || c == '&';
}

static void addItem(float x, float y, uint8_t type) {
  if (ni < MAXI) items[ni++] = { x, y, type, true };
}

static void loadLevel(int n) {
  level = n;
  ne = ni = np = nd = 0;
  killsLvl = 0; hasKey = false; swOn = swTotal = 0;
  objective = objShown = OBJ_NONE; navOk = false; nextNav = 0; nextAcid = 0;
  for (int i = 0; i < MAXB; i++) booms[i].until = 0;
  memset(seen, 0, sizeof(seen));
  for (int y = 0; y < MH; y++) {
    for (int x = 0; x < MW; x++) {
      float cx = x + 0.5f, cy = y + 0.5f;
      uint8_t t = T_FLOOR, f = F_NONE, h = 0;
      switch (LEVELS[n][y][x]) {
        case '#': t = T_BRICK; break;
        case '%': t = T_PANEL; break;
        case '&': t = T_ROCK; break;
        case 'W': t = T_CRACK; h = 3; break;
        case 'C': t = T_CRATE; h = 2; break;
        case 'S': t = T_SWITCH; swTotal++; break;
        case '~': f = F_ACID; break;
        case '>': f = F_EAST; break;
        case '<': f = F_WEST; break;
        case '^': f = F_NORTH; break;
        case 'v': f = F_SOUTH; break;
        case 'P': posX = cx; posY = cy; break;
        case 'E': if (ne < MAXE) en[ne++] = { cx, cy, 30, 0, 0, 0 }; break;
        case 'H': addItem(cx, cy, IT_MED); break;
        case 'A': addItem(cx, cy, IT_AMMO); break;
        case 'X': addItem(cx, cy, IT_EXIT); break;
        case 'K': addItem(cx, cy, IT_KEY); break;
        case 'B': if (np < MAXP) props[np++] = { cx, cy, PR_BARREL, true, 0 }; break;
        case 'O': if (np < MAXP) props[np++] = { cx, cy, PR_PILLAR, true, 0 }; break;
        case 'T': if (np < MAXP) props[np++] = { cx, cy, PR_LAMP, true, 0 }; break;
        case 'D': case 'L': case 'G':
          if (nd < MAXD) {
            char c = LEVELS[n][y][x];
            t = T_DOOR;
            // walls above and below -> the door blocks the east / west direction
            doors[nd++] = { (int8_t)x, (int8_t)y, isSolidWall(x, y - 1) && isSolidWall(x, y + 1),
                            (uint8_t)(c == 'D' ? DOOR_AUTO : c == 'L' ? DOOR_LOCKED : DOOR_GATE), 0.0f, false, 0 };
          }
          break;
        default: break;
      }
      gmap[y][x] = t; fmap_[y][x] = f; cellHp[y][x] = h;
    }
  }
  setAngle(0.0f);
}

static void startLevel(int n) {
  loadLevel(n);
  ammoStart = ammo; killsStart = killsTotal;
  flashUntil = 0; hurtUntil = 0; msgUntil = 0;
  state = ST_INTRO; stateT = millis();
}

static void newGame() {
  hp = 100; ammo = 30; killsTotal = 0;
  startLevel(0);
}

// After dying the same level starts again, not the whole game.
static void retryLevel() {
  hp = 100; ammo = imax(ammoStart, 30); killsTotal = killsStart;
  startLevel(level);
}

// ============================== WORLD HELPERS ==============================
static Door *doorAt(int x, int y) {
  for (int i = 0; i < nd; i++) if (doors[i].x == x && doors[i].y == y) return &doors[i];
  return nullptr;
}

// forSight: a half open door can be seen through, but not walked through
static bool solidAt(float x, float y, bool forSight = false) {
  if (x < 0 || y < 0) return true;
  int ix = (int)x, iy = (int)y;
  if (ix >= MW || iy >= MH) return true;
  uint8_t t = gmap[iy][ix];
  if (t == T_FLOOR) return false;
  if (t != T_DOOR) return true;
  Door *d = doorAt(ix, iy);
  return !d || d->open < (forSight ? 0.5f : 0.85f);
}

static bool blocked(float x, float y) {
  const float r = 0.2f;
  if (solidAt(x - r, y - r) || solidAt(x + r, y - r) || solidAt(x - r, y + r) || solidAt(x + r, y + r)) return true;
  for (int i = 0; i < np; i++) {
    if (!props[i].on || props[i].type == PR_LAMP) continue;
    float dx = props[i].x - x, dy = props[i].y - y;
    if (dx * dx + dy * dy < 0.45f * 0.45f) return true;
  }
  return false;
}

// Can the two points see each other? Walls, closed doors and pillars give cover.
static bool hasLOS(float x0, float y0, float x1, float y1) {
  float dx = x1 - x0, dy = y1 - y0;
  float d = sqrtf(dx * dx + dy * dy);
  for (int i = 0; i < np && d > 0.01f; i++) {
    if (props[i].type != PR_PILLAR) continue;
    float px = props[i].x - x0, py = props[i].y - y0;
    float t = (px * dx + py * dy) / d;                         // distance along the line
    if (t > 0.2f && t < d - 0.2f && fabsf(px * dy - py * dx) / d < 0.28f) return false;
  }
  int steps = (int)(d / 0.15f) + 1;
  for (int i = 1; i < steps; i++) {
    float t = (float)i / steps;
    if (solidAt(x0 + dx * t, y0 + dy * t, true)) return false;
  }
  return true;
}

// Follows a ray from the player to the first wall. Doors are thin and sit in the middle of their cell.
static Hit castRay(float rdx, float rdy, bool mark) {
  Hit h = { 30.0f, 0.0f, T_BRICK, 0, -1, -1 };
  int mx = (int)posX, my = (int)posY;
  float ddx = (rdx == 0.0f) ? 1e30f : fabsf(1.0f / rdx);
  float ddy = (rdy == 0.0f) ? 1e30f : fabsf(1.0f / rdy);
  int stepX = rdx < 0 ? -1 : 1, stepY = rdy < 0 ? -1 : 1;
  float sdx = (rdx < 0 ? posX - mx : mx + 1.0f - posX) * ddx;
  float sdy = (rdy < 0 ? posY - my : my + 1.0f - posY) * ddy;
  int side = 0;
  for (int guard = 0; guard < 48; guard++) {
    if (guard > 0) {
      if (sdx < sdy) { sdx += ddx; mx += stepX; side = 0; }
      else           { sdy += ddy; my += stepY; side = 1; }
      if (mx < 0 || my < 0 || mx >= MW || my >= MH) break;
    }
    if (mark) seen[my][mx] = true;
    uint8_t t = gmap[my][mx];
    if (t == T_FLOOR) continue;
    if (t == T_DOOR) {
      Door *d = doorAt(mx, my);
      if (!d) continue;
      float r = d->vertical ? rdx : rdy;
      if (r == 0.0f) continue;
      float dist = d->vertical ? (mx + 0.5f - posX) / rdx : (my + 0.5f - posY) / rdy;
      if (dist <= 0.0f) continue;
      float along = d->vertical ? posY + dist * rdy - my : posX + dist * rdx - mx;
      if (along < d->open || along >= 1.0f) continue;        // through the opening or past the door
      h.dist = dist; h.u = along - d->open; h.side = d->vertical ? 0 : 1;
    } else {
      if (guard == 0) continue;
      h.dist = side == 0 ? sdx - ddx : sdy - ddy;
      float u = side == 0 ? posY + h.dist * rdy : posX + h.dist * rdx;
      h.u = u - floorf(u); h.side = side;
    }
    h.type = t; h.mx = mx; h.my = my;
    break;
  }
  if (h.dist < 0.05f) h.dist = 0.05f;
  return h;
}

// ============================== GAMEPLAY ==============================
static void hurtPlayer(int dmg, uint32_t now) {
  if (state != ST_PLAY) return;
  hp -= dmg;
  hurtUntil = now + 130;
  if (hp <= 0) { hp = 0; state = ST_DEAD; stateT = now; }
}

static void hurtEnemy(Enemy &e, int dmg, uint32_t now) {
  if (e.state == 3) return;
  e.hp -= dmg;
  e.hurtT = now + 110;
  if (e.state == 0) e.state = 1;
  if (e.hp <= 0) { e.state = 3; killsLvl++; killsTotal++; }
}

static void pressSwitch(int x, int y) {
  if (gmap[y][x] != T_SWITCH) return;
  gmap[y][x] = T_SWITCH_ON;
  swOn++;
  char b[40];
  if (swOn >= swTotal) snprintf(b, sizeof(b), "GATE OPEN");
  else snprintf(b, sizeof(b), "SWITCH %d/%d", swOn, swTotal);
  setMsg(b, 1500);
  nextNav = 0;
}

// Damages a crate or a cracked wall. A broken crate may hold ammo or a medkit.
static void hitCell(int x, int y, int dmg) {
  uint8_t t = gmap[y][x];
  if (t != T_CRATE && t != T_CRACK) return;
  if (cellHp[y][x] > dmg) { cellHp[y][x] -= dmg; return; }
  gmap[y][x] = T_FLOOR;
  nextNav = 0;
  if (t == T_CRACK) { setMsg("SECRET ROOM", 1500); return; }
  int r = random(5);
  if (r < 2) addItem(x + 0.5f, y + 0.5f, IT_AMMO);
  else if (r == 2) addItem(x + 0.5f, y + 0.5f, IT_MED);
}

static void explode(float x, float y, uint32_t now) {
  int slot = 0;
  for (int i = 0; i < MAXB; i++) if (booms[i].until < booms[slot].until) slot = i;
  booms[slot] = { x, y, now + 260 };
  for (int i = 0; i < ne; i++) {
    float d = hypotf(en[i].x - x, en[i].y - y);
    if (d < 2.2f && hasLOS(x, y, en[i].x, en[i].y)) hurtEnemy(en[i], (int)(50.0f * (1.0f - d / 3.0f)), now);
  }
  for (int i = 0; i < np; i++) {                              // other barrels follow a moment later
    if (props[i].on && props[i].type == PR_BARREL && !props[i].fuse &&
        hypotf(props[i].x - x, props[i].y - y) < 2.2f) props[i].fuse = now + 140;
  }
  for (int cy = (int)y - 1; cy <= (int)y + 1; cy++)
    for (int cx = (int)x - 1; cx <= (int)x + 1; cx++)
      if (cx >= 0 && cy >= 0 && cx < MW && cy < MH) hitCell(cx, cy, 9);
  float d = hypotf(posX - x, posY - y);
  if (d < 2.0f && hasLOS(x, y, posX, posY)) hurtPlayer((int)(40.0f * (1.0f - d / 2.4f)), now);
}

static void updateProps(uint32_t now) {
  for (int i = 0; i < np; i++) {
    Prop &p = props[i];
    if (!p.on || !p.fuse || (int32_t)(now - p.fuse) < 0) continue;
    p.on = false;
    nextNav = 0;
    explode(p.x, p.y, now);
  }
}

// Hits the nearest enemy or barrel in the crosshair, otherwise the wall behind it.
static void shoot(uint32_t now) {
  Hit h = castRay(dirX, dirY, false);
  float best = h.dist + 0.3f; int be = -1, bp = -1;
  for (int i = 0; i < ne; i++) {
    if (en[i].state == 3) continue;
    float dx = en[i].x - posX, dy = en[i].y - posY;
    float depth = dx * dirX + dy * dirY;
    if (depth < 0.2f || depth >= best || fabsf(-dx * dirY + dy * dirX) > 0.33f) continue;
    if (!hasLOS(posX, posY, en[i].x, en[i].y)) continue;
    best = depth; be = i;
  }
  for (int i = 0; i < np; i++) {
    if (!props[i].on || props[i].type == PR_LAMP) continue;
    float dx = props[i].x - posX, dy = props[i].y - posY;
    float depth = dx * dirX + dy * dirY;
    if (depth < 0.2f || depth >= best || fabsf(-dx * dirY + dy * dirX) > 0.28f) continue;
    best = depth; be = -1; bp = i;
  }
  if (be >= 0) { hurtEnemy(en[be], random(9, 18), now); return; }
  if (bp >= 0) { if (props[bp].type == PR_BARREL && !props[bp].fuse) props[bp].fuse = now + 1; return; }
  if (h.mx < 0) return;
  if (h.type == T_SWITCH) pressSwitch(h.mx, h.my);
  else hitCell(h.mx, h.my, 1);
}

static void updateDoors(float dt, uint32_t now) {
  for (int i = 0; i < nd; i++) {
    Door &d = doors[i];
    float cx = d.x + 0.5f, cy = d.y + 0.5f;
    float pd = hypotf(posX - cx, posY - cy);
    if (d.kind == DOOR_AUTO) {
      bool near = pd < 1.35f;
      for (int k = 0; k < ne && !near; k++)
        if (en[k].state == 1 && hypotf(en[k].x - cx, en[k].y - cy) < 1.05f) near = true;   // hunting enemies open doors too
      if (near) { d.want = true; d.closeT = now + 1200; }
      else if ((int32_t)(now - d.closeT) >= 0) d.want = false;
    } else if (!d.want) {
      bool ok = d.kind == DOOR_LOCKED ? hasKey : swOn >= swTotal;
      if (d.kind == DOOR_GATE ? ok : (ok && pd < 1.35f)) {
        d.want = true;                                        // stays open
        if (d.kind == DOOR_LOCKED) setMsg("UNLOCKED", 1000);
        nextNav = 0;
      } else if (!ok && pd < 1.1f) setMsg(d.kind == DOOR_LOCKED ? "YOU NEED THE KEY" : "FIND THE SWITCH", 700);
    }
    d.open += (d.want ? 2.6f : -2.0f) * dt;
    if (d.open > 1.0f) d.open = 1.0f;
    if (d.open < 0.0f) d.open = 0.0f;
  }
}

static void updatePlayer(const Input &in, float dt, uint32_t now) {
  setAngle(ang + in.turn * 2.6f * dt);

  float f = in.fwd, s = in.strafe;
  float m = sqrtf(f * f + s * s);
  if (m > 1.0f) { f /= m; s /= m; }
  float spd = 2.7f * (in.run ? 1.6f : 1.0f) * dt;
  float mx = (dirX * f - dirY * s) * spd;
  float my = (dirY * f + dirX * s) * spd;
  if (!blocked(posX + mx, posY)) posX += mx;
  if (!blocked(posX, posY + my)) posY += my;
  bool moving = (m > 0.05f);
  bobAmp = moving ? 1.0f : 0.0f;
  if (moving) bobPh += dt * (in.run ? 13.0f : 9.0f);

  // switches are pressed by walking up to them
  int cx = (int)posX, cy = (int)posY;
  static const int8_t NB[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
  for (int i = 0; i < 4; i++) {
    int x = cx + NB[i][0], y = cy + NB[i][1];
    if (x < 0 || y < 0 || x >= MW || y >= MH || gmap[y][x] != T_SWITCH) continue;
    if (fabsf(x + 0.5f - posX) + fabsf(y + 0.5f - posY) < 1.05f) pressSwitch(x, y);
  }

  if (fmap_[cy][cx] == F_ACID && (int32_t)(now - nextAcid) >= 0) {
    nextAcid = now + 500;
    setMsg("ACID!", 600);
    hurtPlayer(4, now);
    if (state != ST_PLAY) return;
  }

  if (in.fire && (int32_t)(now - nextShot) >= 0) {
    if (ammo > 0) {
      ammo--;
      nextShot = now + 380;
      flashUntil = now + 90;
      shoot(now);
    } else {
      nextShot = now + 400;
      setMsg("NO AMMO", 700);
    }
  }

  for (int i = 0; i < ni; i++) {
    if (!items[i].on) continue;
    float dx = items[i].x - posX, dy = items[i].y - posY;
    if (dx * dx + dy * dy > 0.45f * 0.45f) continue;
    switch (items[i].type) {
      case IT_MED:
        if (hp < 100) { hp = imin(100, hp + 25); items[i].on = false; setMsg("MEDKIT", 900); }
        break;
      case IT_AMMO:
        if (ammo < 99) { ammo = imin(99, ammo + 12); items[i].on = false; setMsg("AMMO", 900); }
        break;
      case IT_KEY:
        hasKey = true; items[i].on = false; nextNav = 0; setMsg("YOU GOT THE KEY", 1500);
        break;
      default:
        state = ST_LEVELDONE; stateT = now;
        break;
    }
  }
}

static bool enemyCanStand(float x, float y) {                  // enemies avoid acid
  return !blocked(x, y) && fmap_[(int)y][(int)x] != F_ACID;
}

static void updateEnemies(float dt, uint32_t now) {
  for (int i = 0; i < ne; i++) {
    Enemy &e = en[i];
    if (e.state == 3) continue;
    float dx = posX - e.x, dy = posY - e.y;
    float d = sqrtf(dx * dx + dy * dy);
    bool see = (d < 9.0f) && hasLOS(e.x, e.y, posX, posY);

    if (e.state == 0) {
      if (see) { e.state = 1; e.nextAtk = now + 700 + random(700); }
      continue;
    }
    if (see && d < 6.5f && (int32_t)(now - e.nextAtk) >= 0) {
      e.nextAtk = now + random(1000, 1900);
      float chance = 0.72f - d * 0.08f;
      if (random(1000) < (int)(chance * 1000)) hurtPlayer(random(4, 10), now);
      if (state != ST_PLAY) return;
    } else if (d > 1.1f) {
      float sp = 1.0f * dt / d;
      float nx = e.x + dx * sp, ny = e.y + dy * sp;
      float ox = e.x, oy = e.y;
      if (enemyCanStand(nx, e.y)) e.x = nx;
      if (enemyCanStand(e.x, ny)) e.y = ny;
      if (fabsf(e.x - ox) + fabsf(e.y - oy) < 0.35f * dt) {     // something is in the way: step sideways
        float sg = ((now / 1500 + i) & 1) ? 1.0f : -1.0f;
        nx = e.x - dy * sp * sg; ny = e.y + dx * sp * sg;
        if (enemyCanStand(nx, e.y)) e.x = nx;
        if (enemyCanStand(e.x, ny)) e.y = ny;
      }
    }
  }
}

// ============================== COMPASS ==============================
// Finds the shortest way to the exit. If a door is in the way: to the key or the next switch.
static bool navOpen(int x, int y, bool hard) {
  uint8_t t = gmap[y][x];
  if (t == T_CRATE) return hard;
  if (t == T_DOOR) {
    Door *d = doorAt(x, y);
    return d && (d->kind == DOOR_AUTO || d->want || (d->kind == DOOR_LOCKED && hasKey));
  }
  if (t != T_FLOOR) return false;
  if (fmap_[y][x] == F_ACID && !hard) return false;
  for (int i = 0; i < np; i++)
    if (props[i].on && props[i].type != PR_LAMP && (int)props[i].x == x && (int)props[i].y == y) return hard && props[i].type == PR_BARREL;
  return true;
}

static void updateNav(uint32_t now) {
  if ((int32_t)(now - nextNav) < 0) return;
  nextNav = now + 250;
  static int16_t from[MW * MH], queue[MW * MH];
  static const int8_t STEP[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
  int start = (int)posY * MW + (int)posX;
  int found = -1, what = OBJ_NONE;
  for (int hard = 0; hard < 2 && found < 0; hard++) {         // 2nd try: through acid and crates
    for (int i = 0; i < MW * MH; i++) from[i] = -1;
    int qh = 0, qt = 0, key = -1, sw = -1, ex = -1;
    queue[qt++] = start; from[start] = start;
    while (qh < qt && ex < 0) {
      int c = queue[qh++], x = c % MW, y = c / MW;
      for (int i = 0; i < ni; i++) {
        if (!items[i].on || (int)items[i].x != x || (int)items[i].y != y) continue;
        if (items[i].type == IT_EXIT) ex = c;
        if (items[i].type == IT_KEY && key < 0) key = c;
      }
      for (int k = 0; k < 4; k++) {
        int nx = x + STEP[k][0], ny = y + STEP[k][1];
        if (nx < 0 || ny < 0 || nx >= MW || ny >= MH) continue;
        if (gmap[ny][nx] == T_SWITCH && sw < 0) sw = c;
        int m = ny * MW + nx;
        if (from[m] >= 0 || !navOpen(nx, ny, hard)) continue;
        from[m] = c; queue[qt++] = m;
      }
    }
    if (ex >= 0)       { found = ex;  what = OBJ_EXIT; }
    else if (key >= 0) { found = key; what = OBJ_KEY; }
    else if (sw >= 0)  { found = sw;  what = OBJ_SWITCH; }
  }
  navOk = found >= 0;
  if (!navOk) return;
  goalX = found % MW; goalY = found / MW;
  int c = found, a = found, b = found;                        // b = two steps ahead of the player
  while (c != start) { b = a; a = c; c = from[c]; }
  navX = b % MW + 0.5f; navY = b / MW + 0.5f;
  if (found == start && what == OBJ_SWITCH) {                 // standing next to it: point at the switch
    for (int k = 0; k < 4; k++) {
      int x = goalX + STEP[k][0], y = goalY + STEP[k][1];
      if (x >= 0 && y >= 0 && x < MW && y < MH && gmap[y][x] == T_SWITCH) { navX = x + 0.5f; navY = y + 0.5f; }
    }
  }
  objective = what;
  if (what != objShown && (int32_t)(now - msgUntil) >= 0) {
    objShown = what;
    setMsg(what == OBJ_EXIT ? "GO TO THE EXIT" : what == OBJ_KEY ? "FIND THE KEY" : "FIND THE SWITCH", 1800);
  }
}

// ============================== RENDERING ==============================
// 17 levels of brightness made of dots: a pixel is lit when the level is above its threshold.
static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
static inline bool dither(int x, int y, int level) { return level > BAYER[y & 3][x & 3]; }

// Wall patterns. u and v go from 0 to 63 across and down the wall.
// Returns 0 = black line, 1 = normal shade, 2 = always bright, 3 = darker shade.
static uint8_t wallTexel(uint8_t type, int u, int v, uint32_t now, uint8_t kind) {
  switch (type) {
    case T_BRICK:
    case T_CRACK: {
      if (type == T_CRACK) {                                   // zigzag crack
        int c = 32 + ((v & 8) ? (v & 7) : 7 - (v & 7)) * 2 - 7;
        if (u > c - 3 && u < c + 3) return 0;
        if (v > 28 && v < 36 && abs(u - 32) < 22 && ((u + v) & 7) < 4) return 0;
      }
      if ((v & 15) < 2) return 0;
      return ((u + ((v >> 4) & 1) * 16) & 31) < 2 ? 0 : 1;
    }
    case T_PANEL:
      if ((u & 31) < 2 || (v > 29 && v < 33)) return 0;
      if (v >= 33) return 3;                                   // darker lower half
      return 1;
    case T_ROCK: {
      int row = v / 13, off = (row * 23) & 63;
      if (v % 13 < 2) return 0;
      return ((u + off) % 27) < 2 ? 0 : (((u + off) / 27 + row) & 1) ? 3 : 1;
    }
    case T_CRATE:
      if (u < 2 || u > 61 || v < 2 || v > 61) return 0;
      if (u < 8 || u > 55 || v < 8 || v > 55) return 2;
      if (abs(u - v) < 4 || abs(u + v - 63) < 4) return 2;
      return 3;
    case T_SWITCH:
    case T_SWITCH_ON: {
      if (u < 14 || u > 49 || v < 12 || v > 51) return wallTexel(T_PANEL, u, v, now, 0);
      if (u < 17 || u > 46 || v < 15 || v > 48) return 2;
      bool on = type == T_SWITCH_ON;
      if (u > 25 && u < 38 && (on ? (v > 32 && v < 45) : (v > 18 && v < 31))) return (on || (now / 350) & 1) ? 2 : 3;
      return 0;
    }
    case T_DOOR:
      if (kind == DOOR_GATE) return ((u & 15) < 5 || (v & 31) < 4) ? 2 : 0;           // bars
      if (u < 3 || u > 60 || v < 3) return 0;
      if (kind == DOOR_LOCKED) {
        int du = u - 32, dv = v - 28;
        if (du * du + dv * dv < 40 || (abs(du) < 3 && v > 28 && v < 46)) return 0;      // keyhole
        if (du * du + dv * dv < 330) return 2;
        return (v & 15) < 3 ? 0 : 3;
      }
      if (u > 48 && u < 54 && v > 28 && v < 38) return 0;                             // handle
      if ((v > 8 && v < 11) || (v > 53 && v < 56) || ((u == 10 || u == 11) && v > 8 && v < 56)) return 0;
      return 2;
    default: return 1;
  }
}

static bool floorPixel(int x, int y, float fx, float fy, uint32_t now) {
  int cx = (int)fx, cy = (int)fy;
  if (fx < 0 || fy < 0 || cx >= MW || cy >= MH) return false;
  uint8_t f = fmap_[cy][cx];
  float u = fx - cx, v = fy - cy;
  if (f == F_NONE) return (y & 3) == 0 && ((x + (((y >> 2) & 1) << 1)) & 3) == 0;     // sparse dots
  if (f == F_ACID) return dither(x, y, (((int)((fx + fy) * 5.0f + now * 0.004f)) & 1) ? 12 : 4);
  float a = f == F_EAST ? u : f == F_WEST ? 1.0f - u : f == F_SOUTH ? v : 1.0f - v;    // along the arrow
  float b = fabsf((f == F_EAST || f == F_WEST ? v : u) - 0.5f);                         // away from its centre
  return (a > 0.12f && a <= 0.52f && b < 0.12f) || (a > 0.52f && b < (0.92f - a) * 0.9f);
}

static void drawColumn(int x, const Hit &h, float rdx, float rdy, uint32_t now) {
  static float rowDist[VIEW_H];
  if (rowDist[VIEW_H - 1] == 0.0f)
    for (int y = HORIZON; y < VIEW_H; y++) rowDist[y] = WALL_SCALE * 0.5f / (y - HORIZON + 0.5f);

  int lineH = (int)(WALL_SCALE / h.dist);
  if (lineH < 1) lineH = 1;
  int y0 = HORIZON - lineH / 2, y1 = y0 + lineH;
  int ys = imax(y0, 0), ye = imin(y1, VIEW_H);
  int shade = SHADE_NEAR - (int)((h.dist - 1.0f) * SHADE_FALLOFF) - (h.side ? SHADE_SIDE : 0);
  if (shade < SHADE_FAR) shade = SHADE_FAR;
  if (shade > SHADE_NEAR) shade = SHADE_NEAR;
  int u = (int)(h.u * 64.0f) & 63;
  bool detail = lineH >= 18;
  uint8_t kind = 0;
  if (h.type == T_DOOR) { Door *d = doorAt(h.mx, h.my); if (d) kind = d->kind; }

  for (int y = ys; y < ye; y++) {
    int s = shade;
    if (detail) {
      switch (wallTexel(h.type, u, (y - y0) * 64 / lineH, now, kind)) {
        case 0: s = 0; break;
        case 2: s = imax(shade + 4, 9); break;
        case 3: s = shade * 5 / 10; break;
        default: break;
      }
    }
    px(x, y, dither(x, y, s));
  }
  for (int y = imax(y1, HORIZON); y < VIEW_H; y++)
    if (floorPixel(x, y, posX + rowDist[y] * rdx, posY + rowDist[y] * rdy, now)) px(x, y, true);
}

static void renderSprites(uint32_t now) {
  static Spr list[MAXE + MAXI + MAXP + MAXB];
  int n = 0;
  auto add = [&](float x, float y, uint8_t a, float scale, bool flash, bool hang) {
    float dx = x - posX, dy = y - posY;
    list[n++] = { dx * dx + dy * dy, x, y, a, scale, flash, hang };
  };
  bool blink = (now / 300) & 1;
  for (int i = 0; i < ne; i++)
    if (en[i].state != 3) add(en[i].x, en[i].y, ART_ENEMY, 0.8f, now < en[i].hurtT, false);
  for (int i = 0; i < ni; i++) {
    if (!items[i].on) continue;
    static const uint8_t ITEM_ART[] = { ART_MEDKIT, ART_AMMO, ART_EXIT, ART_KEY };
    uint8_t t = items[i].type;
    add(items[i].x, items[i].y, ITEM_ART[t], t == IT_EXIT ? 0.9f : t == IT_KEY ? 0.5f : 0.4f, t == IT_KEY && blink, false);
  }
  for (int i = 0; i < np; i++) {
    if (!props[i].on) continue;
    uint8_t t = props[i].type;
    add(props[i].x, props[i].y, t == PR_BARREL ? ART_BARREL : t == PR_PILLAR ? ART_PILLAR : ART_LAMP,
        t == PR_BARREL ? 0.55f : t == PR_PILLAR ? 1.0f : 0.35f, props[i].fuse != 0, t == PR_LAMP);
  }
  for (int i = 0; i < MAXB; i++) if (now < booms[i].until) add(booms[i].x, booms[i].y, ART_BOOM, 1.0f, false, false);

  // far -> near (insertion sort)
  for (int i = 1; i < n; i++) {
    Spr t = list[i]; int j = i - 1;
    while (j >= 0 && list[j].d < t.d) { list[j + 1] = list[j]; j--; }
    list[j + 1] = t;
  }

  float invDet = 1.0f / (planeX * dirY - dirX * planeY);
  for (int k = 0; k < n; k++) {
    const Spr &s = list[k];
    float dx = s.x - posX, dy = s.y - posY;
    float tx = invDet * (dirY * dx - dirX * dy);
    float ty = invDet * (-planeY * dx + planeX * dy);
    if (ty < 0.15f) continue;
    int sx = (int)((W / 2) * (1.0f + tx / ty));
    float full = WALL_SCALE / ty;
    int sh = (int)(full * s.scale);
    if (sh < 2) continue;
    int bottom = s.hang ? HORIZON - (int)(full / 2) + sh : HORIZON + (int)(full / 2);
    int top = bottom - sh;
    int x0 = sx - sh / 2;
    const Art &a = art[s.art];
    for (int x = imax(x0, 0); x < imin(x0 + sh, W); x++) {
      if (ty >= zbuf[x]) continue;
      int tu = (x - x0) * 16 / sh;
      for (int y = imax(top, 0); y < imin(bottom, VIEW_H); y++) {
        int tv = (y - top) * 16 / sh;
        if (!((a.mask[tv] >> (15 - tu)) & 1)) continue;
        px(x, y, s.flash || ((a.white[tv] >> (15 - tu)) & 1));
      }
    }
  }
}

static void renderWorld(uint32_t now) {
  memset(fb, 0, sizeof(fb));
  for (int x = 0; x < W; x++) {
    float camX = 2.0f * x / W - 1.0f;
    float rdx = dirX + planeX * camX, rdy = dirY + planeY * camX;
    Hit h = castRay(rdx, rdy, true);
    zbuf[x] = h.dist;
    drawColumn(x, h, rdx, rdy, now);
  }
  renderSprites(now);
}

static void drawGun(uint32_t now) {
  bool fl = now < flashUntil;
  int cx = GUN_X + (int)(sinf(bobPh) * 3.0f * bobAmp);
  int b = VIEW_H + (int)(fabsf(sinf(bobPh)) * 3.0f * bobAmp) - (fl ? 3 : 0);
  // barrel
  fillRect(cx - 3, b - 29, 7, 5, false);  fillRect(cx - 2, b - 28, 5, 4, true);
  // slide
  fillRect(cx - 5, b - 26, 11, 15, false); fillRect(cx - 4, b - 25, 9, 13, true);
  fillRect(cx, b - 23, 1, 8, false);       // slide groove
  // grip
  fillRect(cx - 6, b - 13, 13, 14, false); fillRect(cx - 5, b - 12, 11, 13, true);
  fillRect(cx - 2, b - 9, 5, 2, false);
  if (fl) {                                // muzzle flash
    int fy = b - 36;
    fillRect(cx - 3, fy - 3, 7, 7, true);
    fillRect(cx - 7, fy, 15, 1, true);
    fillRect(cx, fy - 6, 1, 13, true);
    px(cx - 5, fy - 4, true); px(cx + 5, fy - 4, true);
    px(cx - 5, fy + 4, true); px(cx + 5, fy + 4, true);
  }
}

static void drawCrosshair() {
  pxXor(64, HORIZON);
  pxXor(61, HORIZON); pxXor(67, HORIZON);
  pxXor(64, HORIZON - 3); pxXor(64, HORIZON + 3);
}

// Round compass in the top right corner. Up = straight ahead.
static void drawCompass() {
#if SHOW_COMPASS
  if (!navOk) return;
  const int cx = 119, cy = 8;
  for (int y = -7; y <= 7; y++)
    for (int x = -7; x <= 7; x++) {
      int d = x * x + y * y;
      if (d <= 56) px(cx + x, cy + y, d > 40);
    }
  float r = atan2f(navY - posY, navX - posX) - ang;
  float sx = sinf(r), sy = -cosf(r);
  for (float t = -4.0f; t <= 4.0f; t += 0.5f) px(cx + (int)lroundf(sx * t), cy + (int)lroundf(sy * t), true);
  for (float t = 1.0f; t <= 3.0f; t += 0.5f)                  // arrow head
    for (int k = -1; k <= 1; k += 2)
      px(cx + (int)lroundf(sx * (4.0f - t) - k * sy * t * 0.8f), cy + (int)lroundf(sy * (4.0f - t) + k * sx * t * 0.8f), true);
#endif
}

static void drawHUD() {
  fillRect(0, VIEW_H, W, H - VIEW_H, false);
  for (int x = 0; x < W; x++) px(x, VIEW_H, true);
  char b[32];
  snprintf(b, sizeof(b), "HP%d", hp);              drawText(1, VIEW_H + 2, b);
  snprintf(b, sizeof(b), "AM%d", ammo);            drawText(25, VIEW_H + 2, b);
  snprintf(b, sizeof(b), "K%d/%d", killsLvl, ne);  drawText(45, VIEW_H + 2, b);
  if (swTotal) { snprintf(b, sizeof(b), "S%d/%d", swOn, swTotal); drawText(73, VIEW_H + 2, b); }
  if (hasKey) drawText(93, VIEW_H + 2, "KEY");
  snprintf(b, sizeof(b), "L%d", level + 1);        drawText(120, VIEW_H + 2, b);
}

static void drawMsg(uint32_t now) {
  if (now >= msgUntil) return;
  int w = textWidth(msgBuf, 1);
  fillRect((W - w) / 2 - 2, 1, w + 4, 8, false);
  drawText((W - w) / 2, 3, msgBuf);
}

// ============================== SCREENS ==============================
#if USE_JOYSTICK
  #define START_TXT "PRESS START"
  #define HELP_TXT  "STICK MOVE  BUTTON FIRE"
#else
  #define START_TXT "PRESS X"
  #define HELP_TXT  "R2 SHOOT  L1 RUN"
#endif
static void screenWaiting(uint32_t now) {
  memset(fb, 0, sizeof(fb));
  drawTextCenter(10, "WAITING FOR", 1);
  drawTextCenter(20, "PC PAD", 2);
  drawTextCenter(38, "RUN PAD BRIDGE.PY", 1);
  drawTextCenter(48, (now / 500) & 1 ? "ON YOUR PC" : (USE_BUTTONS ? "OR PRESS A BUTTON" : ""), 1);
  frameRect(0, 0, W, H, true);
}

// The frame lies on the outermost pixels, so you can see that the whole picture is inside the window.
static void screenTitle(uint32_t now) {
  memset(fb, 0, sizeof(fb));
  drawTextCenter(4, "ESP32", 3);
  drawTextCenter(24, "DOOM-LIKE", 2);
  drawTextCenter(42, (now / 450) & 1 ? START_TXT : "", 1);
  drawTextCenter(55, HELP_TXT, 1);
  frameRect(0, 0, W, H, true);
}

static void screenIntro() {
  memset(fb, 0, sizeof(fb));
  char b[20];
  snprintf(b, sizeof(b), "LEVEL %d", level + 1);
  drawTextCenter(9, b, 1);
  drawTextCenter(20, LEVEL_NAMES[level], 2);
  drawTextCenter(39, "FOLLOW THE ARROWS", 1);
  drawTextCenter(49, "TAP START FOR MAP", 1);
  frameRect(0, 0, W, H, true);
}

// Map of what you have seen, 4 x 4 pixels per cell. The game is paused meanwhile.
static void screenMap(uint32_t now) {
  memset(fb, 0, sizeof(fb));
  bool blink = (now / 300) & 1;
  for (int y = 0; y < MH; y++) {
    for (int x = 0; x < MW; x++) {
      if (!seen[y][x]) continue;
      int X = x * 4, Y = y * 4;
      switch (gmap[y][x]) {
        case T_FLOOR:
          if (fmap_[y][x] == F_ACID) { px(X, Y, true); px(X + 2, Y + 2, true); }
          break;
        case T_CRATE:     frameRect(X, Y, 3, 3, true); break;
        case T_SWITCH:    fillRect(X, Y, 4, 4, blink); break;
        case T_DOOR: {
          Door *d = doorAt(x, y);
          if (d && d->open < 0.85f) { if (d->vertical) fillRect(X + 1, Y, 2, 4, true); else fillRect(X, Y + 1, 4, 2, true); }
          break;
        }
        default:          fillRect(X, Y, 4, 4, true); break;
      }
    }
  }
  if (navOk && blink) frameRect(goalX * 4, goalY * 4, 4, 4, true);
  int X = (int)(posX * 4), Y = (int)(posY * 4);
  fillRect(X - 1, Y - 1, 3, 3, true);
  px(X + (int)lroundf(dirX * 3), Y + (int)lroundf(dirY * 3), true);
  drawText(100, 2, "MAP");
  char b[28];
  snprintf(b, sizeof(b), "L%d", level + 1);            drawText(100, 12, b);
  snprintf(b, sizeof(b), "K%d/%d", killsLvl, ne);      drawText(100, 22, b);
  if (swTotal) { snprintf(b, sizeof(b), "S%d/%d", swOn, swTotal); drawText(100, 32, b); }
  if (hasKey) drawText(100, 42, "KEY");
  drawText(100, 56, objective == OBJ_EXIT ? "EXIT" : objective == OBJ_KEY ? "KEY" : objective == OBJ_SWITCH ? "SWITCH" : "", 1, blink);
}

// ============================== SETUP / LOOP ==============================
void setup() {
  Serial.begin(SERIAL_BAUD);
  initButtons();
  initJoystick();
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(I2C_CLOCK);
  delay(100);                                    // let the OLED power up
  if (!i2cProbe(oledAddr)) {                     // wrong address in settings? try the other one
    uint8_t alt = (oledAddr == 0x3C) ? 0x3D : 0x3C;
    if (i2cProbe(alt)) oledAddr = alt;
  }
  oledInit();
  initArt();
  setAngle(0);
  memset(fb, 0, sizeof(fb));
  drawTextCenter(28, "STARTING", 1);
  oledFlush();
}

void loop() {
  static uint32_t lastUs = micros();
  static bool startPrev = true, tapArmed = false, heldPrev = true;
  static uint32_t lastStartEdge = 0, heldSince = 0;
  uint32_t nowUs = micros();
  float dt = (nowUs - lastUs) * 1e-6f;
  lastUs = nowUs;
  if (dt > 0.06f) dt = 0.06f;
  uint32_t now = millis();

  pollSerial(now);
  bool pad = padConnected(now);
  Input in = pad ? padIn : Input{ 0, 0, 0, false, false, false };
  readButtons(in);
  readJoystick(in);
  if (!pad && !buttonsUsed) {
    screenWaiting(now);
    oledInvert(false);
    oledFlush();
    startPrev = true;
    return;
  }

  // edge detect + 200 ms lockout (debounces mechanical buttons)
  bool startEdge = in.start && !startPrev && (now - lastStartEdge) > 200;
  if (startEdge) lastStartEdge = now;
  startPrev = in.start;

  // a short press on the Start button of the box opens the map, holding it is running
  bool tap = false;
  if (startHeld && !heldPrev) { heldSince = now; tapArmed = (state == ST_PLAY); }
  if (!startHeld && heldPrev) { tap = tapArmed && state == ST_PLAY && now - heldSince >= 25 && now - heldSince < 280; tapArmed = false; }
  heldPrev = startHeld;

  bool invert = false;
  switch (state) {
    case ST_TITLE:
      screenTitle(now);
      if (startEdge) newGame();
      break;

    case ST_INTRO:
      screenIntro();
      if (now - stateT > 2200 || (startEdge && now - stateT > 400)) {
        state = ST_PLAY;
        nextShot = now + 400;                    // the start press must not waste a bullet
      }
      break;

    case ST_PLAY:
      if (tap) { state = ST_MAP; stateT = now; break; }
      updatePlayer(in, dt, now);
      if (state == ST_PLAY) updateProps(now);
      if (state == ST_PLAY) updateEnemies(dt, now);
      updateDoors(dt, now);
      updateNav(now);
      renderWorld(now);
      drawGun(now);
      drawCrosshair();
      drawCompass();
      drawHUD();
      drawMsg(now);
      invert = now < hurtUntil;
      break;

    case ST_MAP:
      screenMap(now);
      if (now - stateT > 250 && (startEdge || in.fire)) { state = ST_PLAY; nextShot = now + 400; }
      break;

    case ST_DEAD:
      renderWorld(now);
      drawHUD();
      panel(24, 14, 80, 28);
      drawTextCenter(19, "YOU DIED", 2);
      drawTextCenter(34, (now / 450) & 1 ? START_TXT : "", 1);
      if (startEdge && now - stateT > 600) retryLevel();
      break;

    case ST_LEVELDONE:
      renderWorld(now);
      drawHUD();
      panel(14, 16, 100, 24);
      drawTextCenter(20, "LEVEL CLEAR", 2);
      if (now - stateT > 1600) {
        if (level + 1 >= NLEVELS) { state = ST_WIN; stateT = now; }
        else { ammo = imin(99, ammo + 10); startLevel(level + 1); }
      }
      break;

    case ST_WIN: {
      memset(fb, 0, sizeof(fb));
      drawTextCenter(8, "YOU WIN!", 3);
      char b[24];
      snprintf(b, sizeof(b), "KILLS %d", killsTotal);
      drawTextCenter(36, b, 1);
      drawTextCenter(50, (now / 450) & 1 ? START_TXT : "", 1);
      frameRect(0, 0, W, H, true);
      if (startEdge && now - stateT > 600) state = ST_TITLE;
      break;
    }
  }
  oledInvert(invert);
  oledFlush();
}
