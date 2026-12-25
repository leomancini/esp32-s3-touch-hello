// Hello World + touch tester for the Waveshare ESP32-S3-Touch-LCD-1.69
// ST7789V2 240x280 LCD over SPI, CST816 capacitive touch over I2C.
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
#define TP_SCL 10
#define TP_SDA 11
#define TP_RST 13
#define TP_INT 14
#define TP_ADDR 0x15

#define W 240
#define H 280
#define HEADER_H 62 // title + status readout
#define BTN_X 70
#define BTN_Y 238
#define BTN_W 100
#define BTN_H 30

Adafruit_ST7789 tft(&SPI, LCD_CS, LCD_DC, LCD_RST);

const uint16_t strokeColors[] = {ST77XX_CYAN, ST77XX_YELLOW, ST77XX_MAGENTA,
                                 ST77XX_GREEN, ST77XX_ORANGE, ST77XX_WHITE};
uint8_t colorIdx = 0;
uint8_t chipId = 0;
bool wasDown = false;
int16_t lastX = 0, lastY = 0;
uint32_t touches = 0;

bool tpRead(uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(TP_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)TP_ADDR, (uint8_t)len) != len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

void tpWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(TP_ADDR);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

const char *gestureName(uint8_t g) {
  switch (g) {
    case 0x01: return "SWIPE UP";
    case 0x02: return "SWIPE DOWN";
    case 0x03: return "SWIPE LEFT";
    case 0x04: return "SWIPE RIGHT";
    case 0x05: return "TAP";
    case 0x0B: return "DOUBLE TAP";
    case 0x0C: return "LONG PRESS";
    default:   return "";
  }
}

void centerText(const char *s, int16_t y, uint8_t size, uint16_t fg, uint16_t bg) {
  tft.setTextSize(size);
  tft.setTextColor(fg, bg);
  tft.setCursor((W - (int16_t)strlen(s) * 6 * size) / 2, y);
  tft.print(s);
}

void drawButton() {
  tft.fillRoundRect(BTN_X, BTN_Y, BTN_W, BTN_H, 8, 0x2104);
  tft.drawRoundRect(BTN_X, BTN_Y, BTN_W, BTN_H, 8, ST77XX_WHITE);
  centerText("CLEAR", BTN_Y + 8, 2, ST77XX_WHITE, 0x2104);
}

void drawUI() {
  tft.fillScreen(ST77XX_BLACK);
  centerText("Hello World!", 12, 2, ST77XX_WHITE, ST77XX_BLACK);
  tft.drawFastHLine(0, HEADER_H - 1, W, 0x4208);
  centerText("draw with your finger", 130, 1, 0x7BEF, ST77XX_BLACK);
  drawButton();
}

// Fixed-width lines so each redraw fully overwrites the previous one.
void drawStatus(const char *line1, const char *line2) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%-20s", line1);
  tft.setTextSize(1);
  tft.setTextColor(ST77XX_GREEN, ST77XX_BLACK);
  tft.setCursor(60, 36);
  tft.print(buf);
  snprintf(buf, sizeof(buf), "%-20s", line2);
  tft.setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
  tft.setCursor(60, 48);
  tft.print(buf);
}

void setup() {
  Serial.begin(115200);

  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, LOW);

  SPI.begin(LCD_SCK, -1, LCD_MOSI, LCD_CS);
  tft.init(240, 280); // applies the 20-row offset for the 1.69" panel
  tft.setSPISpeed(40000000);
  tft.setRotation(2); // panel-native orientation, matches the touch axes
  drawUI();
  digitalWrite(LCD_BL, HIGH);

  pinMode(TP_INT, INPUT_PULLUP);
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(60);
  Wire.begin(TP_SDA, TP_SCL, 400000);
  bool ok = tpRead(0xA7, &chipId, 1);
  tpWrite(0xFE, 0x01); // disable auto-sleep so the chip always answers polls

  char l1[24];
  if (ok) snprintf(l1, sizeof(l1), "touch IC 0x%02X ready", chipId);
  else    snprintf(l1, sizeof(l1), "touch IC NOT FOUND");
  drawStatus(l1, "");
  Serial.printf("Hello World! touch chip id: 0x%02X (%s)\n", chipId, ok ? "ok" : "no response");
}

void loop() {
  uint8_t d[6]; // gesture, fingers, XH, XL, YH, YL
  static uint8_t lastGesture = 0;
  static uint32_t lastPrint = 0;

  if (tpRead(0x01, d, 6)) {
    bool down = d[1] > 0;
    int16_t x = ((d[2] & 0x0F) << 8) | d[3];
    int16_t y = ((d[4] & 0x0F) << 8) | d[5];
    uint8_t g = d[0];

    if (down && x < W && y < H) {
      bool inBtn = x >= BTN_X && x < BTN_X + BTN_W && y >= BTN_Y && y < BTN_Y + BTN_H;
      if (!wasDown) {
        touches++;
        colorIdx = (colorIdx + 1) % (sizeof(strokeColors) / sizeof(strokeColors[0]));
        if (inBtn) drawUI();
      }
      if (!inBtn && y >= HEADER_H + 3) {
        uint16_t c = strokeColors[colorIdx];
        if (wasDown && lastY >= HEADER_H + 3) tft.drawLine(lastX, lastY, x, y, c);
        tft.fillCircle(x, y, 2, c);
      }
      char l1[24];
      snprintf(l1, sizeof(l1), "x:%3d y:%3d  #%lu", x, y, (unsigned long)touches);
      drawStatus(l1, gestureName(g));
      if (!wasDown || millis() - lastPrint > 100) {
        Serial.printf("touch x=%d y=%d gesture=0x%02X\n", x, y, g);
        lastPrint = millis();
      }
      lastX = x;
      lastY = y;
    } else if (wasDown) {
      Serial.printf("release gesture=0x%02X %s\n", g, gestureName(g));
    }
    if (g != lastGesture && g != 0) {
      char l1[24];
      snprintf(l1, sizeof(l1), "x:%3d y:%3d  #%lu", lastX, lastY, (unsigned long)touches);
      drawStatus(l1, gestureName(g));
    }
    lastGesture = g;
    wasDown = down;
  }
  delay(8);
}
