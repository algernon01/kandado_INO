#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#define NUM_LOCKERS 4

// LED pins (RGB)
const int RED_PINS[NUM_LOCKERS]   = {27, 14, 12, 13};
const int GREEN_PINS[NUM_LOCKERS] = {32, 33, 25, 26};
const int BLUE_PINS[NUM_LOCKERS]  = {15, 5, 18, 22};

// Ultrasonic pins (TRIG / ECHO)
const int TRIG_PINS[NUM_LOCKERS] = {4, 17, 21, 23};
const int ECHO_PINS[NUM_LOCKERS] = {16, 35, 34, 36};

// WiFi credentials
//const char* ssid = "KAWAII";
//const char* password = "mxUge7mq";

const char* ssid = "ENOBIOWIFI";
const char* password = "PLDTWIFIy9qkc?";

// PHP API server URL
const char* server_url = "http://192.168.1.110/kandado/api/locker_api.php";

// Timing
unsigned long lastFetch = 0;
const unsigned long fetchInterval = 5000; // every 5s
unsigned long lastUltrasonicCheck = 0;
const unsigned long ultrasonicInterval = 2000; // every 2s

// States
int lastServerState[NUM_LOCKERS] = {0}; // 0=available, 1=occupied, 2=on hold
int lastItemState[NUM_LOCKERS]   = {0}; // 0=empty, 1=item

// --- PWM setup constants ---
const int LEDC_FREQ = 5000;
const int LEDC_RES = 8; // 0-255

// --- Item detect threshold (13 inches) ---
#define ITEM_DISTANCE_INCHES 13.0
const float ITEM_THRESHOLD_CM = ITEM_DISTANCE_INCHES * 2.54f;

HardwareSerial MasterSerial(1); // UART1 to Master

// --- Forward declarations ---
void fetchLockerStatus();
void updateLockerLED(int locker, int serverState, int itemState);
long readUltrasonicCM(int trigPin, int echoPin);
void sendLockerStatusUART(int locker, int itemState);
void updateItemServer(int locker, int itemState);

void setup() {
  Serial.begin(115200);
  MasterSerial.begin(9600, SERIAL_8N1, 16, 17); // RX1, TX1 to Master

  // LED setup with PWM
  for (int i = 0; i < NUM_LOCKERS; i++) {
    ledcAttachPin(RED_PINS[i], i);
    ledcSetup(i, LEDC_FREQ, LEDC_RES);

    ledcAttachPin(GREEN_PINS[i], i + NUM_LOCKERS);
    ledcSetup(i + NUM_LOCKERS, LEDC_FREQ, LEDC_RES);

    ledcAttachPin(BLUE_PINS[i], i + 2 * NUM_LOCKERS);
    ledcSetup(i + 2 * NUM_LOCKERS, LEDC_FREQ, LEDC_RES);

    pinMode(TRIG_PINS[i], OUTPUT);
    pinMode(ECHO_PINS[i], INPUT);
  }

  // WiFi connect
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nConnected to WiFi!");
}

void loop() {
  // Fetch server states every fetchInterval
  if (millis() - lastFetch > fetchInterval) {
    fetchLockerStatus();
    lastFetch = millis();
  }

  // Check ultrasonic sensors every ultrasonicInterval
  if (millis() - lastUltrasonicCheck > ultrasonicInterval) {
    for (int i = 0; i < NUM_LOCKERS; i++) {
      long distance = readUltrasonicCM(TRIG_PINS[i], ECHO_PINS[i]);
      int currentItemState = (distance > 0 && distance < ITEM_THRESHOLD_CM) ? 1 : 0;

      // Only send update if item state changed
      if (currentItemState != lastItemState[i]) {
        lastItemState[i] = currentItemState;
        sendLockerStatusUART(i, lastItemState[i]);
        updateItemServer(i, lastItemState[i]);
        Serial.printf("Locker %d: %s (%.1f cm)\n", i + 1, currentItemState ? "ITEM" : "EMPTY", (float)distance);
      }

      // Always refresh LED regardless
      updateLockerLED(i, lastServerState[i], lastItemState[i]);
    }
    lastUltrasonicCheck = millis();
  }
}

// --- Fetch API and update LEDs ---
void fetchLockerStatus() {
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    http.begin(server_url);
    int httpCode = http.GET();

    if (httpCode == 200) {
      String payload = http.getString();
      DynamicJsonDocument doc(2048);
      DeserializationError err = deserializeJson(doc, payload);

      if (!err) {
        for (int i = 0; i < NUM_LOCKERS; i++) {
          const char* status = doc[String(i + 1)]["status"];
          int currentServerState = 0; // default available

          if (status) {
            if (strcmp(status, "occupied") == 0) currentServerState = 1;
            else if (strcmp(status, "hold") == 0) currentServerState = 2;
          }

          if (currentServerState != lastServerState[i]) {
            lastServerState[i] = currentServerState;
            Serial.printf("Locker %d SERVER state changed to: %s\n", i + 1,
              currentServerState == 0 ? "AVAILABLE" : currentServerState == 1 ? "OCCUPIED" : "ON HOLD");
          }
        }
      } else {
        Serial.println("JSON parse error");
      }
    } else {
      Serial.printf("HTTP GET failed, code: %d\n", httpCode);
    }
    http.end();
  }
}

// --- Update LED colors ---
void updateLockerLED(int locker, int serverState, int itemState) {
  int redChannel = locker;
  int greenChannel = locker + NUM_LOCKERS;
  int blueChannel = locker + 2 * NUM_LOCKERS;

  switch(serverState) {
    case 0: // available = green
      ledcWrite(redChannel, 0);
      ledcWrite(greenChannel, 255);
      ledcWrite(blueChannel, 0);
      break;
    case 1: // occupied
      if (itemState == 1) { // occupied + item = red
        ledcWrite(redChannel, 255);
        ledcWrite(greenChannel, 0);
        ledcWrite(blueChannel, 0);
      } else { // occupied but empty = ORANGE (reduced green to avoid yellow)
        ledcWrite(redChannel, 255);
        ledcWrite(greenChannel, 100); // <-- tuned for a truer orange
        ledcWrite(blueChannel, 0);
      }
      break;
    case 2: // on hold = blue
      ledcWrite(redChannel, 0);
      ledcWrite(greenChannel, 0);
      ledcWrite(blueChannel, 255);
      break;
  }
}

// --- Ultrasonic distance in cm ---
long readUltrasonicCM(int trigPin, int echoPin) {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  long duration = pulseIn(echoPin, HIGH, 30000);
  if (duration == 0) return -1;
  return duration * 0.034 / 2;
}

// --- Send status to Master via UART ---
void sendLockerStatusUART(int locker, int itemState) {
  String msg = "LOCKER:" + String(locker + 1) + ":" + (itemState ? "ITEM" : "EMPTY");
  MasterSerial.println(msg);  
}

// --- Update item state on server ---
void updateItemServer(int locker, int itemState) {
  if(WiFi.status() == WL_CONNECTED){
    HTTPClient http;
    String url = String(server_url) + "?update_item=" + String(locker + 1) + "&item=" + String(itemState);
    http.begin(url);
    http.GET();
    http.end();
  }
}
