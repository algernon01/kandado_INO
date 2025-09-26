/****************************************************
 * Kandado Locker – Slave 1 Smooth UI (ESP32 + TFT_eSPI)
 * - No splash, no full-card redraws
 * - Stay in edit mode after '#': show "Checking..." and hide caret
 * - Exit edit ONLY when a D:<top>|<bottom> arrives from main
 * - Two info lines, second line in accent cyan
 * - Partial redraws only (prompt strip, boxes, caret, info strips)
 ****************************************************/

#include <Arduino.h>
#include <Keypad.h>
#include <TFT_eSPI.h>
#include <SPI.h>

#ifndef __has_include
  #define __has_include(x) 0
#endif

#if defined(LOAD_GFXFF) && \
    __has_include(<Fonts/FreeSansBold12pt7b.h>) && \
    __has_include(<Fonts/FreeSansBold18pt7b.h>) && \
    __has_include(<Fonts/FreeSans12pt7b.h>)
  #define USE_GFXFF 1
  #include <Fonts/FreeSansBold12pt7b.h>
  #include <Fonts/FreeSansBold18pt7b.h>
  #include <Fonts/FreeSans12pt7b.h>
#else
  #define USE_GFXFF 0
#endif

using FontTag = const void*;

#if USE_GFXFF
  #define FT_TITLE  ((FontTag)&FreeSansBold18pt7b)
  #define FT_SUB    ((FontTag)&FreeSans12pt7b)
  #define FT_BODY   ((FontTag)&FreeSansBold12pt7b)
#else
  #define FT_TITLE  ((FontTag)1)   // -> setTextFont(4)
  #define FT_SUB    ((FontTag)2)   // -> setTextFont(2)
  #define FT_BODY   ((FontTag)3)   // -> setTextFont(2)
#endif

// ---------------------- Keypad ----------------------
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

// ---------------------- TFT -------------------------
TFT_eSPI TFT = TFT_eSPI();

// ---------------------- UARTs -----------------------
#define UART_RX_PIN 16
#define UART_TX_PIN 17
#define UART2_RX_PIN 19
#define UART2_TX_PIN 18
HardwareSerial SerialUART2(1);

// ---------------------- Theme -----------------------
#define COL_BG       0x0000   // black
#define COL_PANEL    0x0861   // deep slate
#define COL_PANEL2   0x1082   // slightly lighter slate
#define COL_ACCENT   0x07FF   // cyan/teal
#define COL_PRIMARY  0xFFFF   // white
#define COL_MUTED    0x7BEF   // gray
#define COL_BORDER   0x4228   // subtle border
#define COL_GOOD     0x07E0   // green

// ---------------------- State -----------------------
String displayLine1 = "";
String displayLine2 = "";
String inputBuffer  = "";

char   lastKeySent = 0;
unsigned long lastKeySentTime = 0;
const unsigned long debounceDelay = 200;

bool   editing = false;
bool   waitingResult = false;   // <--- NEW: block keypad after '#'

String uiPromptShown   = "";
String uiMaskedShown   = "";
int    uiCaretIndex    = -1;
bool   caretOn         = false;
unsigned long lastBlink = 0;
const unsigned long blinkInterval = 550;

const int MAX_CODE_LEN = 6;

// ---------------------- Layout ----------------------
int headerH, footerH, cardX, cardY, cardW, cardH;
int boxesY, boxesH, boxGap, boxW, boxesStartX;
int promptY, promptH;
int caretY, caretHalfW;

inline int boxX(int i) { return boxesStartX + i * (boxW + boxGap); }
inline int boxY()      { return boxesY; }

// ---------------------- Font helpers ----------------
static inline void uiSetFont(FontTag tag, int fallbackBitmapFont) {
#if USE_GFXFF
  TFT.setFreeFont(reinterpret_cast<const GFXfont*>(tag));
#else
  if (tag == FT_TITLE)      TFT.setTextFont(4);
  else if (tag == FT_SUB)   TFT.setTextFont(2);
  else if (tag == FT_BODY)  TFT.setTextFont(2);
  else                      TFT.setTextFont(fallbackBitmapFont);
#endif
}
static inline int fontHeightFor(FontTag tag, int fallbackBitmapFont) {
  uiSetFont(tag, fallbackBitmapFont);
  return TFT.fontHeight();
}

// ---------------------- Utility ---------------------
static inline String stars(int n){ String s; s.reserve(n); for(int i=0;i<n;i++) s+='*'; return s; }

String makeMasked(const String &raw) {
  int len = raw.length();
  if (len == 0) return "";
  if (len <= 3) return stars(len);
  return stars(3) + raw.substring(3);
}

// Clears only a rectangular strip and draws centered text with soft-fit.
void drawStringFitStrip(const String &text, int cx, int y,
                        int stripX, int stripY, int stripW, int stripH,
                        FontTag font, uint16_t color, int maxW) {
  TFT.fillRect(stripX, stripY, stripW, stripH, COL_PANEL);
  TFT.setTextDatum(MC_DATUM);
  uiSetFont(font, 2);
  String s = text;
  while (TFT.textWidth(s) > maxW && s.length() > 0) s.remove(s.length() - 1);
  TFT.setTextColor(color, COL_PANEL);
  TFT.drawString(s, cx, y);
}

void drawBoxOutline(int i, bool filled) {
  int x = boxX(i), y = boxY();
  TFT.drawRoundRect(x, y, boxW, boxesH, 8, filled ? COL_ACCENT : COL_BORDER);
}

void drawBoxContent(int i, char c, bool hasChar) {
  int x = boxX(i), y = boxY();
  TFT.fillRoundRect(x+2, y+2, boxW-4, boxesH-4, 6, COL_PANEL);
  if (hasChar) {
    TFT.setTextDatum(MC_DATUM);
    uiSetFont(FT_TITLE, 4);
    TFT.setTextColor(COL_PRIMARY, COL_PANEL);
    String s; s += c;
    TFT.drawString(s, x + boxW/2, y + boxesH/2 + 2);
  }
}

void drawCaretAt(int index, bool on) {
  if (index < 0 || index >= MAX_CODE_LEN) return;
  int cx = boxX(index) + boxW/2;
  TFT.drawFastHLine(cx - caretHalfW, caretY, caretHalfW * 2, on ? COL_ACCENT : COL_PANEL);
}

// ---------------------- One-time chrome --------------
void layoutCompute() {
  headerH = 52; footerH = 30;
  int w = TFT.width(), h = TFT.height();
  cardX = 14; cardY = headerH + 10;
  cardW = w - cardX * 2; cardH = h - headerH - footerH - 20;

  boxesH = 50; boxGap = 10;
  boxW   = (cardW - (boxGap * (MAX_CODE_LEN - 1)) - 32) / MAX_CODE_LEN;
  if (boxW < 34) boxW = 34;
  boxesStartX = cardX + (cardW - (boxW * MAX_CODE_LEN + boxGap * (MAX_CODE_LEN - 1))) / 2;
  boxesY = cardY + cardH/2 + 8;

  promptY = cardY + cardH/2 - 40; promptH = 44;

  caretY = boxesY + boxesH - 8; caretHalfW = boxW / 6;
}

void drawHeader() {
  int w = TFT.width();
  TFT.fillRect(0, 0, w, headerH, COL_PANEL);
  TFT.fillRect(0, headerH-3, w, 3, COL_ACCENT);

  int cx = 18, cy = headerH/2 + 2;
  TFT.drawRoundRect(cx-2, cy-16, 26, 20, 6, COL_ACCENT);
  TFT.fillRoundRect(cx-6, cy-2, 34, 20, 6, COL_ACCENT);

  TFT.setTextDatum(ML_DATUM);
  uiSetFont(FT_TITLE, 4);
  TFT.setTextColor(COL_PRIMARY, COL_PANEL);
  TFT.drawString("KANDADO", 56, headerH/2 - 6);

  uiSetFont(FT_SUB, 2);
  TFT.setTextColor(COL_MUTED, COL_PANEL);
  TFT.drawString("Locker System", 56, headerH/2 + 16);
}

void drawFooter() {
  int y = TFT.height() - footerH;
  TFT.fillRect(0, y, TFT.width(), footerH, COL_PANEL);
  TFT.drawFastHLine(0, y, TFT.width(), COL_BORDER);
  TFT.setTextDatum(MC_DATUM);
  uiSetFont(FT_SUB, 2);
  TFT.setTextColor(COL_MUTED, COL_PANEL);
  TFT.drawString("* Delete    # Enter", TFT.width()/2, y + footerH/2);
}

void drawCardShell() {
  TFT.fillRoundRect(cardX+2, cardY+3, cardW, cardH, 12, 0x2104); // shadow
  TFT.fillRoundRect(cardX, cardY, cardW, cardH, 12, COL_PANEL);  // main
  TFT.drawFastHLine(cardX+10, cardY+6, cardW-20, COL_PANEL2);    // top accent
  TFT.drawRoundRect(cardX, cardY, cardW, cardH, 12, COL_BORDER); // border
  // fill inner once so later strip updates match background
  TFT.fillRoundRect(cardX+6, cardY+6, cardW-12, cardH-12, 8, COL_PANEL);
}

// ---------------------- Area helpers -----------------
void clearBoxesArea() {
  int bx = boxesStartX - 6;
  int bw = (boxW * MAX_CODE_LEN + boxGap * (MAX_CODE_LEN - 1)) + 12;
  int by = boxesY - 6;
  int bh = boxesH + 12;
  TFT.fillRoundRect(bx, by, bw, bh, 6, COL_PANEL);
}

void drawBoxesFrame(const String& masked) {
  for (int i = 0; i < MAX_CODE_LEN; i++) {
    bool filled = (i < (int)masked.length());
    drawBoxOutline(i, filled);
    drawBoxContent(i, filled ? masked[i] : ' ', filled);
  }
}

// ---------------------- Dynamic UI ------------------
void showPrompt(const String &prompt) {
  if (prompt == uiPromptShown) return;
  int stripX = cardX + 10, stripY = promptY - promptH/2;
  int stripW = cardW - 20, stripH = promptH;
  drawStringFitStrip(prompt, cardX + cardW/2, promptY,
                     stripX, stripY, stripW, stripH,
                     FT_TITLE, COL_PRIMARY, cardW - 40);
  uiPromptShown = prompt;
}

void updateBoxes(const String &masked) {
  int oldLen = uiMaskedShown.length(), newLen = masked.length();
  for (int i = 0; i < MAX_CODE_LEN; i++) {
    char oldC = (i < oldLen) ? uiMaskedShown[i] : 0;
    char newC = (i < newLen) ? masked[i]       : 0;
    if (oldC != newC) {
      drawBoxOutline(i, newC != 0);
      drawBoxContent(i, newC, newC != 0);
    }
  }
  uiMaskedShown = masked;
}

void moveCaretTo(int newIndex) {
  if (newIndex == uiCaretIndex) return;
  if (uiCaretIndex >= 0) drawCaretAt(uiCaretIndex, false);
  uiCaretIndex = newIndex;
  if (uiCaretIndex >= 0) drawCaretAt(uiCaretIndex, caretOn);
}

void showInfoLines(const String &l1, const String &l2) {
  int halfH  = (cardH-12)/2;
  int titleH = fontHeightFor(FT_TITLE, 4);
  int gap    = 6;
  int yCenter= cardY + cardH/2;
  int y1     = yCenter - (titleH/2) - gap;
  int y2     = yCenter + (titleH/2) + gap;

  drawStringFitStrip(l1, cardX + cardW/2, y1,
                     cardX+6, cardY+6,   cardW-12, halfH,
                     FT_TITLE, COL_PRIMARY, cardW - 40);

  drawStringFitStrip(l2, cardX + cardW/2, y2,
                     cardX+6, yCenter,    cardW-12, halfH,
                     FT_TITLE, COL_ACCENT, cardW - 40);

  uiPromptShown = "";
  uiMaskedShown = "";
}

// enter edit without repainting card chrome
void enterEditIfNeeded() {
  if (editing) return;
  // clear the two info strips by drawing empty content
  showInfoLines("", "");
  editing = true;
  String masked = makeMasked(inputBuffer);
  showPrompt("Enter Code");
  drawBoxesFrame(masked);
  caretOn = true;
  moveCaretTo(min((int)masked.length(), MAX_CODE_LEN - 1));
}

// leave edit and show current info lines
void exitEditToInfo() {
  if (!editing) return;
  // stop caret
  if (uiCaretIndex >= 0) drawCaretAt(uiCaretIndex, false);
  editing = false;
  uiCaretIndex = -1;
  caretOn = false;
  waitingResult = false;

  // clear prompt + boxes area only
  int stripX = cardX + 10, stripY = promptY - promptH/2;
  int stripW = cardW - 20, stripH = promptH;
  TFT.fillRect(stripX, stripY, stripW, stripH, COL_PANEL);
  clearBoxesArea();

  inputBuffer = ""; // clear after we leave edit
  showInfoLines(displayLine1, displayLine2);
}

// ---------------------- App Logic -------------------
void uiInit() {
  TFT.init();
  TFT.setRotation(1);
  TFT.invertDisplay(false);

  TFT.fillScreen(COL_BG);
  layoutCompute();
  drawHeader();
  drawFooter();
  drawCardShell();

  // start with empty info strips; main will send D: default if needed
  showInfoLines("", "");
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);       // link to main
  SerialUART2.begin(9600, SERIAL_8N1, UART2_RX_PIN, UART2_TX_PIN); // optional forward port

  for (int i = 0; i < ROWS; i++) pinMode(rowPins[i], INPUT_PULLUP);
  for (int i = 0; i < COLS; i++) pinMode(colPins[i], INPUT_PULLUP);

  uiInit();
}

void handleIncoming() {
  if (!Serial2.available()) return;
  String line = Serial2.readStringUntil('\n');
  line.trim();

  if (line.startsWith("STATUS:")) {
    // forward status to aux UART if you need it
    SerialUART2.println(line);
  }

  if (line.startsWith("D:")) {
    int sep = line.indexOf('|');
    displayLine1 = (sep > 0) ? line.substring(2, sep) : line.substring(2);
    displayLine2 = (sep > 0) ? line.substring(sep + 1) : "";

    // whenever main sends a display message, show it NOW.
    if (editing) exitEditToInfo();
    showInfoLines(displayLine1, displayLine2);
  }
}

void handleKeypad() {
  char key = keypad.getKey();
  if (!key) return;

  if (waitingResult) return; // ignore keys while waiting for main's response

  if (key == lastKeySent && (millis() - lastKeySentTime) <= debounceDelay) return;
  lastKeySent = key; lastKeySentTime = millis();

  if (key == '*') {
    if (inputBuffer.length() > 0) {
      inputBuffer.remove(inputBuffer.length() - 1);
      enterEditIfNeeded();
      String masked = makeMasked(inputBuffer);
      showPrompt("Enter Code");
      updateBoxes(masked);
      moveCaretTo(inputBuffer.length() ? (int)inputBuffer.length() - 1 : 0);
    }
  } else if (key == '#') {
    if (inputBuffer.length() > 0) {
      // send to main but STAY in edit mode.
      Serial2.print("ENTER:" + inputBuffer + "\n");

      // small waiting state: show prompt, hide caret
      showPrompt("Checking...");
      if (uiCaretIndex >= 0) drawCaretAt(uiCaretIndex, false);
      uiCaretIndex = -1;
      caretOn = false;

      waitingResult = true;
    }
  } else if (isDigit(key) && (int)inputBuffer.length() < MAX_CODE_LEN) {
    inputBuffer += key;
    enterEditIfNeeded();
    String masked = makeMasked(inputBuffer);
    showPrompt("Enter Code");
    updateBoxes(masked);
    moveCaretTo(min((int)inputBuffer.length(), MAX_CODE_LEN) - 1);
  }
}

void handleBlink() {
  if (!editing) return;
  if (uiCaretIndex < 0) return;  // caret hidden (e.g., during "Checking...")
  unsigned long now = millis(); 
  if (now - lastBlink >= blinkInterval) {
    lastBlink = now;
    caretOn = !caretOn;
    drawCaretAt(uiCaretIndex, caretOn);
  }
}

void loop() {
  handleIncoming();
  handleKeypad();
  handleBlink();
}
