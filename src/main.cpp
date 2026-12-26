// Feature demo for the Waveshare ESP32-S3-Touch-LCD-1.69
//   MOTION  QMI8658 accelerometer + gyro (marble level, live readouts)
//   CLOCK   PCF85063 real-time clock
//   BUZZER  touch piano + melodies on the buzzer
//   DRAW    CST816 touch drawing pad
// Every frame is drawn into an off-screen canvas and pushed in one go, so
// nothing flickers.
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

// ---- Pins ----
#define LCD_DC 4
#define LCD_CS 5
#define LCD_SCK 6
#define LCD_MOSI 7
#define LCD_RST 8
#define LCD_BL 15
#define I2C_SCL 10
#define I2C_SDA 11
#define TP_RST 13
#define TP_INT 14
#define BUZZER 42

// ---- I2C addresses ----
#define TP_ADDR 0x15
#define RTC_ADDR 0x51
uint8_t imuAddr = 0x6B; // QMI8658, 0x6A on some boards

// ---- Layout ----
#define W 240
#define H 280
#define TAB_H 44 // tab bar along the top; pages draw below it
#define TAB_X 22 // inset so the rounded screen corners don't clip the end tabs
#define TAB_W 49

// ---- Colours (RGB565) ----
#define C_BG 0x0000
#define C_PANEL 0x18E3
#define C_LINE 0x4208
#define C_DIM 0x7BEF
#define C_TEXT 0xFFFF
#define C_ACCENT 0x05FF
#define C_GREEN 0x07E0
#define C_YELLOW 0xFFE0
#define C_RED 0xF800
#define C_ORANGE 0xFD20

Adafruit_ST7789 tft(&SPI, LCD_CS, LCD_DC, LCD_RST);
GFXcanvas16 *cv;

enum Page { P_MOTION, P_CLOCK, P_BUZZER, P_DRAW, P_COUNT };
const char *pageNames[P_COUNT] = {"MOTION", "CLOCK", "BUZZER", "DRAW"};
Page page = P_MOTION;

// ================= I2C helpers =================
bool i2cRead(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)len) != len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// ================= Touch (CST816) =================
struct Touch {
  bool down = false, pressed = false, released = false;
  int16_t x = 0, y = 0;
  uint8_t gesture = 0;
} touch;
bool touchOk = false;

void touchBegin() {
  pinMode(TP_INT, INPUT_PULLUP);
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(60);
  uint8_t id;
  touchOk = i2cRead(TP_ADDR, 0xA7, &id, 1);
  i2cWrite(TP_ADDR, 0xFE, 0x01); // disable auto-sleep so polls always answer
}

void touchUpdate() {
  uint8_t d[6]; // gesture, fingers, XH, XL, YH, YL
  bool was = touch.down;
  if (i2cRead(TP_ADDR, 0x01, d, 6)) {
    int16_t x = ((d[2] & 0x0F) << 8) | d[3];
    int16_t y = ((d[4] & 0x0F) << 8) | d[5];
    touch.down = d[1] > 0 && x < W && y < H;
    touch.gesture = d[0];
    if (touch.down) {
      touch.x = x;
      touch.y = y;
    }
  }
  touch.pressed = touch.down && !was;
  touch.released = !touch.down && was;
}

bool inRect(int16_t x, int16_t y, int16_t w, int16_t h) {
  return touch.x >= x && touch.x < x + w && touch.y >= y && touch.y < y + h;
}

// ================= Buzzer =================
struct Note {
  uint16_t freq; // 0 = rest
  uint16_t ms;
};
const Note BEEPS[] = {{2700, 90}, {0, 90}, {2700, 90}, {0, 90}, {2700, 90}};
const Note MELODY[] = {{659, 130}, {784, 130}, {1047, 130}, {988, 130}, {784, 130},
                       {1319, 260}, {0, 70},   {1175, 130}, {1047, 400}};
const Note *seq = nullptr;
uint8_t seqLen = 0, seqIdx = 0;
uint32_t seqNext = 0;
uint16_t heldFreq = 0;
bool toneOn = false;

void buzz(uint16_t freq) {
  if (freq) tone(BUZZER, freq);
  else if (toneOn) noTone(BUZZER);
  toneOn = freq != 0;
}

void playSeq(const Note *s, uint8_t n) {
  seq = s;
  seqLen = n;
  seqIdx = 0;
  seqNext = millis();
}
#define PLAY(s) playSeq(s, sizeof(s) / sizeof(s[0]))

void buzzerUpdate() {
  if (!seq || millis() < seqNext) return;
  if (seqIdx >= seqLen) {
    buzz(0);
    seq = nullptr;
    return;
  }
  buzz(seq[seqIdx].freq);
  seqNext = millis() + seq[seqIdx].ms;
  seqIdx++;
}

// Sustained tone while a piano key is held.
void holdTone(uint16_t freq) {
  if (seq || freq == heldFreq) return;
  heldFreq = freq;
  buzz(freq);
}

// ================= IMU (QMI8658) =================
bool imuOk = false;
float ax, ay, az, gx, gy, gz, imuTemp;
float gyroBias[3] = {0, 0, 0};

void imuBegin() {
  uint8_t id = 0;
  for (uint8_t a : {0x6B, 0x6A}) {
    if (i2cRead(a, 0x00, &id, 1) && id == 0x05) {
      imuAddr = a;
      imuOk = true;
      break;
    }
  }
  if (!imuOk) return;
  i2cWrite(imuAddr, 0x02, 0x40); // CTRL1: register auto-increment
  i2cWrite(imuAddr, 0x03, 0x15); // CTRL2: accel +-4g, 235Hz
  i2cWrite(imuAddr, 0x04, 0x55); // CTRL3: gyro +-512dps, 235Hz
  i2cWrite(imuAddr, 0x06, 0x11); // CTRL5: low-pass filters on
  i2cWrite(imuAddr, 0x08, 0x03); // CTRL7: enable accel + gyro
}

void imuUpdate() {
  uint8_t d[14];
  if (!imuOk || !i2cRead(imuAddr, 0x33, d, 14)) return;
  auto s16 = [&](int i) { return (int16_t)(d[i] | (d[i + 1] << 8)); };
  imuTemp = s16(0) / 256.0f;
  ax = s16(2) / 8192.0f;
  ay = s16(4) / 8192.0f;
  az = s16(6) / 8192.0f;
  float raw[3] = {s16(8) / 64.0f, s16(10) / 64.0f, s16(12) / 64.0f};

  // Auto-zero the gyro's resting drift: whenever a second's worth of
  // readings barely changes, the board is sitting still, so that average
  // is the drift.
  static float lo[3], hi[3], sum[3];
  static int n = 0;
  for (int i = 0; i < 3; i++) {
    if (n == 0) lo[i] = hi[i] = raw[i], sum[i] = 0;
    lo[i] = min(lo[i], raw[i]);
    hi[i] = max(hi[i], raw[i]);
    sum[i] += raw[i];
  }
  if (++n >= 24) {
    bool still = true;
    for (int i = 0; i < 3; i++) still &= (hi[i] - lo[i]) < 3.0f;
    if (still)
      for (int i = 0; i < 3; i++) gyroBias[i] = sum[i] / n;
    n = 0;
  }
  gx = raw[0] - gyroBias[0];
  gy = raw[1] - gyroBias[1];
  gz = raw[2] - gyroBias[2];
}

// ================= RTC (PCF85063) =================
struct DateTime {
  int y, mo, d, h, mi, s;
};
bool rtcOk = false;
DateTime now = {2026, 1, 1, 0, 0, 0};

uint8_t bcd(int v) { return ((v / 10) << 4) | (v % 10); }
int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }

int weekday(int y, int m, int d) { // 0 = Sunday
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y--;
  return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

void rtcSet(const DateTime &t) {
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(0x04);
  Wire.write(bcd(t.s)); // also clears the oscillator-stopped flag
  Wire.write(bcd(t.mi));
  Wire.write(bcd(t.h));
  Wire.write(bcd(t.d));
  Wire.write(weekday(t.y, t.mo, t.d));
  Wire.write(bcd(t.mo));
  Wire.write(bcd(t.y - 2000));
  Wire.endTransmission();
}

// Returns false if the RTC lost power and its time can't be trusted.
bool rtcRead(DateTime &t) {
  uint8_t d[7];
  if (!i2cRead(RTC_ADDR, 0x04, d, 7)) return false;
  t.s = unbcd(d[0] & 0x7F);
  t.mi = unbcd(d[1] & 0x7F);
  t.h = unbcd(d[2] & 0x3F);
  t.d = unbcd(d[3] & 0x3F);
  t.mo = unbcd(d[5] & 0x1F);
  t.y = 2000 + unbcd(d[6]);
  return !(d[0] & 0x80);
}

DateTime buildTime() {
  static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  char m[4] = {0};
  DateTime t;
  sscanf(__DATE__, "%3s %d %d", m, &t.d, &t.y);
  sscanf(__TIME__, "%d:%d:%d", &t.h, &t.mi, &t.s);
  t.mo = (strstr(months, m) - months) / 3 + 1;
  return t;
}

long long stamp(const DateTime &t) {
  return ((((t.y * 100LL + t.mo) * 100 + t.d) * 100 + t.h) * 100 + t.mi) * 100 + t.s;
}

void rtcBegin() {
  rtcOk = i2cPresent(RTC_ADDR);
  if (!rtcOk) return;
  i2cWrite(RTC_ADDR, 0x00, 0x00); // normal mode, 24h, oscillator running
  DateTime t, b = buildTime();
  // First boot or lost power: fall back to the time this firmware was built.
  if (!rtcRead(t) || stamp(t) < stamp(b)) rtcSet(b);
}

// Serial command "T2026-12-25 14:03:22" sets the clock.
void serialUpdate() {
  static char line[40];
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[n] = 0;
      DateTime t;
      if (line[0] == 'T' &&
          sscanf(line + 1, "%d-%d-%d %d:%d:%d", &t.y, &t.mo, &t.d, &t.h, &t.mi, &t.s) == 6) {
        rtcSet(t);
        Serial.printf("clock set to %04d-%02d-%02d %02d:%02d:%02d\n", t.y, t.mo, t.d, t.h, t.mi, t.s);
      }
      n = 0;
    } else if (n < sizeof(line) - 1) {
      line[n++] = c;
    }
  }
}

// ================= Drawing helpers =================
void cText(const char *s, int16_t cx, int16_t y, uint8_t size, uint16_t color) {
  cv->setTextSize(size);
  cv->setTextColor(color);
  cv->setCursor(cx - (int16_t)strlen(s) * 3 * size, y);
  cv->print(s);
}

void button(const char *label, int16_t x, int16_t y, int16_t w, int16_t h, bool active) {
  cv->fillRoundRect(x, y, w, h, 8, active ? C_TEXT : C_PANEL);
  cv->drawRoundRect(x, y, w, h, 8, active ? C_TEXT : C_DIM);
  cText(label, x + w / 2, y + (h - 14) / 2, 2, active ? C_BG : C_TEXT);
}

void drawChrome() {
  cv->fillRect(0, 0, W, TAB_H, C_BG);
  for (int i = 0; i < P_COUNT; i++) {
    bool on = i == page;
    if (on) cv->fillRoundRect(TAB_X + i * TAB_W + 2, 13, TAB_W - 4, 24, 6, C_TEXT);
    cText(pageNames[i], TAB_X + i * TAB_W + TAB_W / 2, 21, 1, on ? C_BG : C_DIM);
  }
}

void clearContent() { cv->fillRect(0, TAB_H, W, H - TAB_H, C_BG); }

// ================= Pages =================
void pageMotion() {
  clearContent();
  if (!imuOk) {
    cText("motion sensor not found", W / 2, 136, 1, C_RED);
    return;
  }
  // Marble level: the marble rolls toward whichever side is tilted down.
  const int16_t cx = W / 2, cy = 122, r = 70;
  static float bx = 0, by = 0;
  // The sensor is mounted a quarter turn from the screen: its Y is screen X.
  // Measured on the board: sensor Y points to screen-right, sensor X points
  // to screen-top. Signs chosen so the marble rolls downhill.
  bx += (constrain(-ay, -1.0f, 1.0f) - bx) * 0.3f;
  by += (constrain(ax, -1.0f, 1.0f) - by) * 0.3f;
  bool level = fabsf(bx) < 0.04f && fabsf(by) < 0.04f;
  cv->drawCircle(cx, cy, r, C_DIM);
  cv->drawCircle(cx, cy, r / 2, C_LINE);
  cv->drawCircle(cx, cy, 10, level ? C_GREEN : C_LINE);
  cv->drawFastHLine(cx - r, cy, 2 * r, C_LINE);
  cv->drawFastVLine(cx, cy - r, 2 * r, C_LINE);
  float px = bx * (r - 8), py = by * (r - 8);
  cv->fillCircle(cx + (int16_t)px, cy + (int16_t)py, 8, level ? C_GREEN : C_ORANGE);

  char buf[40];
  snprintf(buf, sizeof(buf), "accel %+5.2f %+5.2f %+5.2f g", ax, ay, az);
  cText(buf, W / 2, 204, 1, C_TEXT);

  // Gyro bars: rotation rate around each axis, +-300 deg/s full scale.
  const float g[3] = {gx, gy, gz};
  const char *names[3] = {"gx", "gy", "gz"};
  const uint16_t colors[3] = {C_RED, C_GREEN, C_ACCENT};
  for (int i = 0; i < 3; i++) {
    int16_t y = 220 + i * 14, mid = 112, half = 76;
    cv->setTextSize(1);
    cv->setTextColor(C_DIM);
    cv->setCursor(18, y);
    cv->print(names[i]);
    cv->drawFastHLine(mid - half, y + 3, 2 * half, C_LINE);
    int16_t len = constrain(g[i] / 300.0f, -1.0f, 1.0f) * half;
    if (len >= 0) cv->fillRect(mid, y, len + 1, 7, colors[i]);
    else cv->fillRect(mid + len, y, -len + 1, 7, colors[i]);
    snprintf(buf, sizeof(buf), "%+4.0f", g[i]);
    cv->setTextColor(C_TEXT);
    cv->setCursor(196, y);
    cv->print(buf);
  }
  snprintf(buf, sizeof(buf), "deg/s      chip %.1f C", imuTemp);
  cText(buf, W / 2, 264, 1, C_DIM);
}

void pageClock() {
  static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  clearContent();
  if (!rtcOk) {
    cText("clock chip not found", W / 2, 136, 1, C_RED);
    return;
  }
  char buf[24];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d", now.h, now.mi, now.s);
  cv->setTextSize(4, 7); // stretched tall to fill the height
  cv->setTextColor(C_TEXT);
  cv->setCursor(W / 2 - 8 * 24 / 2 + 2, 92);
  cv->print(buf);
  int mo = constrain(now.mo, 1, 12);
  snprintf(buf, sizeof(buf), "%s %d %s", days[weekday(now.y, mo, now.d)], now.d, mons[mo - 1]);
  cText(buf, W / 2, 176, 3, C_YELLOW);
  cText("PCF85063 real-time clock", W / 2, 226, 1, C_DIM);
}

void pageBuzzer() {
  static const uint16_t freqs[8] = {523, 587, 659, 698, 784, 880, 988, 1047};
  static const char *names[8] = {"C", "D", "E", "F", "G", "A", "B", "C"};
  const int16_t kx = 8, ky = 52, kw = 28, kh = 152;
  clearContent();

  int held = -1;
  if (touch.down && inRect(kx, ky, kw * 8, kh)) held = (touch.x - kx) / kw;
  holdTone(held >= 0 ? freqs[held] : 0);

  for (int i = 0; i < 8; i++) {
    bool on = i == held;
    cv->fillRoundRect(kx + i * kw, ky, kw - 2, kh, 4, on ? C_DIM : C_TEXT);
    cText(names[i], kx + i * kw + kw / 2 - 1, ky + kh - 22, 2, C_BG);
  }
  char buf[24];
  if (held >= 0) snprintf(buf, sizeof(buf), "%s  %d Hz", names[held], freqs[held]);
  else snprintf(buf, sizeof(buf), seq ? "playing..." : "touch a key");
  cText(buf, W / 2, 211, 1, held >= 0 || seq ? C_TEXT : C_DIM);

  bool melody = touch.down && inRect(14, 226, 104, 40);
  bool beep = touch.down && inRect(122, 226, 104, 40);
  button("MELODY", 14, 226, 104, 40, melody);
  button("BEEP", 122, 226, 104, 40, beep);
  if (touch.pressed && melody) PLAY(MELODY);
  if (touch.pressed && beep) PLAY(BEEPS);
}

bool drawFresh = true;
void pageDraw() {
  static const uint16_t colors[] = {C_ACCENT, C_YELLOW, 0xF81F, C_GREEN, C_ORANGE, C_TEXT};
  static uint8_t ci = 0;
  static int16_t lx = -1, ly = -1;
  const int16_t top = TAB_H + 4, bottom = 232;
  if (drawFresh) {
    clearContent();
    cText("draw with your finger", W / 2, 136, 1, C_LINE);
    drawFresh = false;
    lx = -1;
  }
  bool onClear = touch.down && inRect(70, 240, 100, 28);
  if (touch.pressed && onClear) drawFresh = true;
  if (touch.pressed) ci = (ci + 1) % 6;
  if (touch.down && touch.y >= top && touch.y <= bottom) {
    if (lx >= 0) {
      // three offset lines make a stroke about 3px wide
      cv->drawLine(lx, ly, touch.x, touch.y, colors[ci]);
      cv->drawLine(lx + 1, ly, touch.x + 1, touch.y, colors[ci]);
      cv->drawLine(lx, ly + 1, touch.x, touch.y + 1, colors[ci]);
    }
    cv->fillCircle(touch.x, touch.y, 1, colors[ci]);
    lx = touch.x;
    ly = touch.y;
  } else {
    lx = -1;
  }
  cv->fillRect(0, 235, W, H - 235, C_BG);
  button("CLEAR", 70, 240, 100, 28, onClear);
  char buf[16];
  snprintf(buf, sizeof(buf), "%3d,%3d", touch.x, touch.y);
  cv->setTextSize(1);
  cv->setTextColor(C_DIM);
  cv->setCursor(180, 250);
  cv->print(buf);
}

// ================= Main =================
void setup() {
  Serial.begin(115200);
  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, LOW);
  pinMode(BUZZER, OUTPUT);
  digitalWrite(BUZZER, LOW);

  SPI.begin(LCD_SCK, -1, LCD_MOSI, LCD_CS);
  tft.init(240, 280);
  tft.setSPISpeed(40000000);
  tft.setRotation(2); // panel-native orientation, matches the touch axes
  tft.fillScreen(C_BG);
  cv = new GFXcanvas16(W, H);
  digitalWrite(LCD_BL, HIGH);

  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  touchBegin();
  imuBegin();
  rtcBegin();

  Serial.printf("feature demo: canvas=%s touch=%s imu=%s(0x%02X) rtc=%s\n",
                cv && cv->getBuffer() ? "ok" : "FAILED", touchOk ? "ok" : "MISSING",
                imuOk ? "ok" : "MISSING", imuAddr, rtcOk ? "ok" : "MISSING");
}

void loop() {
  static uint32_t lastLog = 0;
  serialUpdate();
  touchUpdate();
  buzzerUpdate();
  imuUpdate();
  if (rtcOk) rtcRead(now);

  if (touch.pressed && touch.y < TAB_H) {
    Page next = (Page)constrain((touch.x - TAB_X) / TAB_W, 0, P_COUNT - 1);
    if (next != page) {
      page = next;
      holdTone(0);
      drawFresh = true;
    }
  }

  if (cv && cv->getBuffer()) {
    switch (page) {
      case P_MOTION: pageMotion(); break;
      case P_CLOCK:  pageClock();  break;
      case P_BUZZER: pageBuzzer(); break;
      case P_DRAW:   pageDraw();   break;
      default: break;
    }
    drawChrome();
    tft.drawRGBBitmap(0, 0, cv->getBuffer(), W, H);
  }

  static uint32_t frames = 0;
  frames++;
  if (millis() - lastLog >= 1000) {
    Serial.printf("rtc %04d-%02d-%02d %02d:%02d:%02d | acc %+.2f %+.2f %+.2f g | gyro %+.1f %+.1f %+.1f dps | %.1fC | %lu fps\n",
                  now.y, now.mo, now.d, now.h, now.mi, now.s, ax, ay, az, gx, gy, gz, imuTemp,
                  (unsigned long)frames);
    frames = 0;
    lastLog = millis();
  }
}
