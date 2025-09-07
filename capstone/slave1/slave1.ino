#include <Keypad.h>
#include <TFT_eSPI.h>  // Uses Setup_ILI9486_ESP32.h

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

TFT_eSPI TFT = TFT_eSPI();

#define UART_RX_PIN 16
#define UART_TX_PIN 17

// Added UART1 pins for forwarding status messages to Slave 2
#define UART2_RX_PIN 19
#define UART2_TX_PIN 18
HardwareSerial SerialUART2(1);  // UART1 instance on ESP32

// Define colors explicitly (16-bit 5-6-5 format)
#define TFT_BLACK 0x0000
#define TFT_WHITE 0xFFFF
#define TFT_YELLOW 0xFFE0
#define TFT_GREEN 0x07E0

String displayLine1 = "";
String displayLine2 = "";
String inputBuffer = "";
String lastDisplayedLine1 = "";
String lastDisplayedLine2 = "";
String lastPrompt = "";
String lastInputShown = "";

char lastKeySent = 0;
unsigned long lastKeySentTime = 0;
const unsigned long debounceDelay = 200;

// Draw a filled 5-point star centered at (x,y) with radius and color
void drawStar(int x, int y, int radius, uint16_t color) {
  float angle = TWO_PI / 5;
  float halfAngle = angle / 2.0;

  int starX[10];
  int starY[10];

  for (int i = 0; i < 5; i++) {
    // Outer vertex
    starX[i * 2] = x + int(radius * cos(i * angle - HALF_PI));
    starY[i * 2] = y + int(radius * sin(i * angle - HALF_PI));

    // Inner vertex
    starX[i * 2 + 1] = x + int((radius * 0.45) * cos(i * angle + halfAngle - HALF_PI));
    starY[i * 2 + 1] = y + int((radius * 0.45) * sin(i * angle + halfAngle - HALF_PI));
  }

  // Draw filled star by filling triangles between center and consecutive points
  TFT.startWrite();
  for (int i = 0; i < 10; i++) {
    int next = (i + 1) % 10;
    TFT.fillTriangle(x, y, starX[i], starY[i], starX[next], starY[next], color);
  }
  TFT.endWrite();
}

// Draw star border fully covering all edges with no gaps or overlaps
void drawStarBorder(uint16_t color) {
  int radius = 12;    // star radius
  int spacing = radius * 2; // nominal spacing between stars (diameter)

  int width = TFT.width();
  int height = TFT.height();

  int starsX = width / spacing;
  int starsY = height / spacing;

  // Adjust spacing to fit stars evenly along edges
  float spacingX = (float)width / starsX;
  float spacingY = (float)height / starsY;

  TFT.startWrite();

  // Top edge stars (y = radius)
  for (int i = 0; i < starsX; i++) {
    int x = int(i * spacingX + spacingX / 2);
    if (x < radius) x = radius;
    if (x > width - radius) x = width - radius;
    drawStar(x, radius, radius, color);
  }

  // Bottom edge stars (y = height - radius)
  for (int i = 0; i < starsX; i++) {
    int x = int(i * spacingX + spacingX / 2);
    if (x < radius) x = radius;
    if (x > width - radius) x = width - radius;
    drawStar(x, height - radius, radius, color);
  }

  // Left edge stars (x = radius)
  for (int i = 1; i < starsY - 1; i++) {  // avoid corners
    int y = int(i * spacingY + spacingY / 2);
    if (y < radius) y = radius;
    if (y > height - radius) y = height - radius;
    drawStar(radius, y, radius, color);
  }

  // Right edge stars (x = width - radius)
  for (int i = 1; i < starsY - 1; i++) {  // avoid corners
    int y = int(i * spacingY + spacingY / 2);
    if (y < radius) y = radius;
    if (y > height - radius) y = height - radius;
    drawStar(width - radius, y, radius, color);
  }

  TFT.endWrite();
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
  SerialUART2.begin(9600, SERIAL_8N1, UART2_RX_PIN, UART2_TX_PIN);

  // Setup keypad pins as INPUT_PULLUP for ESP32
  for (int i = 0; i < ROWS; i++) pinMode(rowPins[i], INPUT_PULLUP);
  for (int i = 0; i < COLS; i++) pinMode(colPins[i], INPUT_PULLUP);

  TFT.init();
  TFT.setRotation(1);
  TFT.fillScreen(TFT_BLACK);

  drawStarBorder(TFT_YELLOW);

  TFT.setFreeFont(&FreeSansBold18pt7b);
  TFT.setTextDatum(MC_DATUM);
  TFT.setTextColor(TFT_GREEN, TFT_BLACK);
  TFT.drawString("Slave Ready", TFT.width() / 2, TFT.height() / 2);
  delay(1000);

  TFT.fillScreen(TFT_BLACK);
  drawStarBorder(TFT_YELLOW);
}

void loop() {
  if (Serial2.available()) {
    String line = Serial2.readStringUntil('\n');
    line.trim();

    if (line.startsWith("STATUS:")) {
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
        // If 3 or fewer digits → all masked
        for (int i = 0; i < len; i++) maskedInput += '*';
      } else {
        // First 3 always masked
        maskedInput = "***";
        // Show only the rest after the 3rd digit
        maskedInput += inputBuffer.substring(3);
      }


      updateDisplay("Enter Code:", maskedInput);
      lastPrompt = "Enter Code:";
      lastInputShown = maskedInput;
    }
  } else {
    lastKeySent = 0;
    if (inputBuffer.length() == 0 && (lastPrompt != displayLine1 || lastInputShown != displayLine2)) {
      updateDisplay(displayLine1, displayLine2);
      lastPrompt = displayLine1;
      lastInputShown = displayLine2;
    }
  }
}

// Draw string fitting inside display width with padding (avoids overlapping stars)
void drawStringFit(const String &text, int x, int y, uint16_t color) {
  TFT.setFreeFont(&FreeSansBold18pt7b);
  TFT.setTextDatum(MC_DATUM);

  int padding = 36;          // Increased padding to avoid star borders
  int maxWidth = TFT.width() - padding * 2;

  String toDisplay = text;
  while (TFT.textWidth(toDisplay + "...") > maxWidth && toDisplay.length() > 0) {
    toDisplay.remove(toDisplay.length() - 1);
  }
  if (toDisplay != text) toDisplay += "...";

  TFT.setTextColor(color, TFT_BLACK);
  TFT.drawString(toDisplay, x, y);
}

// Update display lines with proper margin and clearing area
void updateDisplay(String line1, String line2) {
  int y1 = TFT.height() / 2 - 30;
  int y2 = TFT.height() / 2 + 30;
  int clearHeight = 48;
  int padding = 36;  // Increased padding to avoid erasing stars

  TFT.startWrite();

  if (line1 != lastDisplayedLine1) {
    TFT.fillRect(padding, y1 - clearHeight / 2, TFT.width() - padding * 2, clearHeight, TFT_BLACK);
    drawStringFit(line1, TFT.width() / 2, y1, TFT_WHITE);
    lastDisplayedLine1 = line1;
  }

  if (line2 != lastDisplayedLine2) {
    TFT.fillRect(padding, y2 - clearHeight / 2, TFT.width() - padding * 2, clearHeight, TFT_BLACK);
    drawStringFit(line2, TFT.width() / 2, y2, TFT_YELLOW);
    lastDisplayedLine2 = line2;
  }

  TFT.endWrite();
}
