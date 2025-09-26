/****************************************************
 * ESP32 + Keypad + TFT_eSPI (ILI9486)
 * Pro UI redesign: clean header + centered card
 * - Tries to use FreeSansBold18pt7b if available (no hard include)
 * - Falls back gracefully to built-in font 4
 * - Minimal redraw (smooth) + consistent margins
 * - Preserves keypad, UART forwarding, masking, debounce
 ****************************************************/

#include <SPI.h>
#include <Keypad.h>
#include <TFT_eSPI.h>   // Uses Setup_ILI9486_ESP32.h

// ---------- Optional FreeSans auto-detect (no compile error if missing) ----------
#if defined(__has_include)
  #if __has_include(<Fonts/FreeSansBold18pt7b.h>)
    #include <Fonts/FreeSansBold18pt7b.h>
    #define USE_FREESANS 1
  #else
    #define USE_FREESANS 0
  #endif
#else
  #define USE_FREESANS 0
#endif

// ---------------- Keypad ----------------
const byte ROWS = 4;
const byte COLS = 3;
char keys[ROWS][COLS] = {
  {'1','2','3'},
  {'4','5','6'},
  {'7','8','9'},
  {'*','0','#'}
};
byte rowPins[ROWS] = {32, 33, 25, 26};
byte colPins[COLS] = {27, 14, 12};
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ---------------- TFT ----------------
TFT_eSPI TFT = TFT_eSPI();

// ---------------- UART Pins ----------------
#define UART_RX_PIN 16
#define UART_TX_PIN 17

// UART1 for forwarding status to Slave 2
#define UART2_RX_PIN 19
#define UART2_TX_PIN 18
HardwareSerial SerialUART2(1);  // UART1 instance on ESP32

// ---------------- Colors (16-bit 565) ----------------
#define TFT_BLACK     0x0000
#define TFT_WHITE     0xFFFF
#define TFT_YELLOW    0xFFE0
#define TFT_GREEN     0x07E0
#define TFT_GREY      0x7BEF
#define TFT_DARKGREY  0x39E7

// ---------------- UI State ----------------
String displayLine1 = "";
String displayLine2 = "";
String inputBuffer  = "";

String lastDisplayedLine1 = "";
String lastDisplayedLine2 = "";
String lastPrompt         = "";
String lastInputShown     = "";

char lastKeySent = 0;
unsigned long lastKeySentTime = 0;
const unsigned long debounceDelay = 200;

// ---------------- Layout Metrics ----------------
struct Layout {
  int headerH;       // header height
  int headerPad;     // header side padding
  int contentPad;    // inner padding in the card
  int cardW, cardH;  // centered card dimensions
  int cardX, cardY;  // top-left of card
  int line1Y;        // y positions inside the card
  int line2Y;
} L;

// Forward decls
void drawUIFrame(const String& headerText, bool ready);
void redrawCardShell();
void drawHeader(const String& title, bool ready);
void drawAccentUnderline();
void updateDisplay(String line1, String line2);
String fitTextWithinWidth(const String& text, int maxWidth);
void drawLineInCard(const String& text, int centerY, uint16_t color, String &lastCache);
inline void setUIFont();

// ---------------- Setup ----------------
void setup() {
  Serial.begin(115200);

  // UART to Slave 1
  Serial2.begin(9600, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
  // UART1 forwarding to Slave 2
  SerialUART2.begin(9600, SERIAL_8N1, UART2_RX_PIN, UART2_TX_PIN);

  // Keypad pins (ESP32 need INPUT_PULLUP)
  for (int i = 0; i < ROWS; i++) pinMode(rowPins[i], INPUT_PULLUP);
  for (int i = 0; i < COLS; i++) pinMode(colPins[i], INPUT_PULLUP);

  // TFT init
  TFT.init();
  TFT.setRotation(1);
  TFT.fillScreen(TFT_BLACK);

  // Compute layout now that we know width/height
  const int W = TFT.width();
  const int H = TFT.height();

  L.headerH    = 54;      // tall enough for 18pt-ish
  L.headerPad  = 16;
  L.contentPad = 18;

  // Card dims (centered)
  L.cardW = W - 40;               // side margin of ~20px
  L.cardH = 140;                  // enough for two lines
  L.cardX = (W - L.cardW) / 2;
  L.cardY = (H - L.cardH) / 2 + 6; // visually centered slightly lower

  // Line positions inside the card
  L.line1Y = L.cardY + L.cardH/2 - 28;
  L.line2Y = L.cardY + L.cardH/2 + 28;

  // Initial frame
  drawUIFrame("Slave Ready", true);
  updateDisplay("Slave Ready", "");  // brief splash
  delay(1000);

  // Clear to idle UI
  drawUIFrame("Idle", true);
  updateDisplay("", "");
}

// ---------------- Loop ----------------
void loop() {
  // Inbound messages from Slave 1
  if (Serial2.available()) {
    String line = Serial2.readStringUntil('\n');
    line.trim();

    if (line.startsWith("STATUS:")) {
      // Forward status lines to Slave 2
      SerialUART2.println(line);
    }

    if (line.startsWith("D:")) {
      int sep = line.indexOf('|');
      displayLine1 = (sep > 0) ? line.substring(2, sep) : line.substring(2);
      displayLine2 = (sep > 0) ? line.substring(sep + 1) : "";

      if (inputBuffer.length() == 0) {
        if (lastPrompt != displayLine1 || lastInputShown != displayLine2) {
          updateDisplay(displayLine1, displayLine2);
          lastPrompt = displayLine1;
          lastInputShown = displayLine2;
        }
      }
    }
  }

  // Keypad handling
  char key = keypad.getKey();
  if (key) {
    if (key != lastKeySent || (millis() - lastKeySentTime) > debounceDelay) {
      lastKeySent = key;
      lastKeySentTime = millis();

      if (key == '*') {
        if (inputBuffer.length() > 0) inputBuffer.remove(inputBuffer.length() - 1);
      } else if (key == '#') {
        if (inputBuffer.length() > 0) {
          Serial2.print("ENTER:" + inputBuffer + "\n");
          inputBuffer = "";
        }
      } else if (isDigit(key) && inputBuffer.length() < 6) {
        inputBuffer += key;
      }

      // Build masked input
      String maskedInput = "";
      int len = inputBuffer.length();

      if (len <= 3) {
        for (int i = 0; i < len; i++) maskedInput += '*';
      } else {
        maskedInput = "***";
        maskedInput += inputBuffer.substring(3);
      }

      // Show live input in card
      drawHeader("Enter Code", true); // subtle hint in header while typing
      updateDisplay("Enter Code:", maskedInput);
      lastPrompt = "Enter Code:";
      lastInputShown = maskedInput;
    }
  } else {
    lastKeySent = 0;
    if (inputBuffer.length() == 0 && (lastPrompt != displayLine1 || lastInputShown != displayLine2)) {
      drawHeader("Idle", true);
      updateDisplay(displayLine1, displayLine2);
      lastPrompt = displayLine1;
      lastInputShown = displayLine2;
    }
  }
}

// ==================== UI Helpers ====================

inline void setUIFont() {
#if USE_FREESANS
  TFT.setFreeFont(&FreeSansBold18pt7b);
#else
  // Fallback: built-in font 4 (readable, similar weight/height)
  TFT.setTextFont(4);
#endif
  TFT.setTextDatum(MC_DATUM);
}

// Draw entire frame once (header + card shell)
void drawUIFrame(const String& headerText, bool ready) {
  TFT.startWrite();
  TFT.fillScreen(TFT_BLACK);
  drawHeader(headerText, ready);
  redrawCardShell();
  TFT.endWrite();
}

// Header bar with centered title, status dot, and accent underline
void drawHeader(const String& title, bool ready) {
  const int W = TFT.width();
  // Header background (keep black for a slick look)
  TFT.fillRect(0, 0, W, L.headerH, TFT_BLACK);

  // Status dot at left
  const int dotR = 6;
  const int dotX = L.headerPad + dotR;
  const int dotY = L.headerH / 2 + 2;
  TFT.fillCircle(dotX, dotY, dotR, ready ? TFT_GREEN : TFT_DARKGREY);
  TFT.drawCircle(dotX, dotY, dotR, TFT_GREY);

  // Title centered
  setUIFont();
  TFT.setTextColor(TFT_WHITE, TFT_BLACK);

  // Fit title to width if long
  String t = fitTextWithinWidth(title, TFT.width() - (L.headerPad*2 + 32));
  TFT.drawString(t, W / 2, dotY);

  // Thin yellow accent underline
  drawAccentUnderline();
}

// Thin accent line under header
void drawAccentUnderline() {
  TFT.drawFastHLine(0, L.headerH, TFT.width(), TFT_YELLOW);
  // add a soft shadow line
  TFT.drawFastHLine(0, L.headerH + 1, TFT.width(), TFT_DARKGREY);
}

// Card shell: subtle shadow + rounded rect + border
void redrawCardShell() {
  // Shadow
  TFT.fillRoundRect(L.cardX + 2, L.cardY + 4, L.cardW, L.cardH, 14, TFT_DARKGREY);
  // Body
  TFT.fillRoundRect(L.cardX, L.cardY, L.cardW, L.cardH, 16, TFT_BLACK);
  // Border
  TFT.drawRoundRect(L.cardX, L.cardY, L.cardW, L.cardH, 16, TFT_YELLOW);

  // Section divider inside card (between two lines)
  int midY = L.cardY + L.cardH/2;
  TFT.drawFastHLine(L.cardX + 14, midY, L.cardW - 28, TFT_GREY);
}

// Fit + ellipsize to given pixel width using current font
String fitTextWithinWidth(const String& text, int maxWidth) {
  if (text.length() == 0) return text;
  setUIFont();
  if (TFT.textWidth(text) <= maxWidth) return text;

  String tmp = text;
  const int ellipsisW = TFT.textWidth("...");
  while (tmp.length() > 0 && (TFT.textWidth(tmp) + ellipsisW) > maxWidth) {
    tmp.remove(tmp.length() - 1);
  }
  if (tmp.length() == 0) return "...";
  return tmp + "...";
}

// Draw line text centered inside the card at centerY
void drawLineInCard(const String& text, int centerY, uint16_t color, String &lastCache) {
  if (text == lastCache) return;

  // Clear only the band where the line sits
  const int clearH = 60;  // tall band for this font
  int clearY = centerY - clearH/2;
  TFT.fillRect(L.cardX + L.contentPad, clearY, L.cardW - 2*L.contentPad, clearH, TFT_BLACK);

  // Draw text centered
  setUIFont();
  TFT.setTextColor(color, TFT_BLACK);

  String fitted = fitTextWithinWidth(text, L.cardW - 2*L.contentPad);
  TFT.drawString(fitted, L.cardX + L.cardW/2, centerY);

  lastCache = text;
}

// Update the two text lines in the card
void updateDisplay(String line1, String line2) {
  TFT.startWrite();
  drawLineInCard(line1, L.line1Y, TFT_WHITE,  lastDisplayedLine1);
  drawLineInCard(line2, L.line2Y, TFT_YELLOW, lastDisplayedLine2);
  TFT.endWrite();
}
