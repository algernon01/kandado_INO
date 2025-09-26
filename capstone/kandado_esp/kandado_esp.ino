#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>

// ---------------- Constants ----------------
#define NUM_LOCKERS 4
const int RELAY_PINS[NUM_LOCKERS]       = {25, 26, 27, 14};
const int LIGHT_RELAY_PINS[NUM_LOCKERS] = {15, 2, 5, 22};
const int DOOR_SENSOR_PINS[NUM_LOCKERS] = {33, 32, 21, 23};
#define BUZZER_PIN 13
#define RS485_RX 19
#define RS485_TX 18
#define RS485_DE_RE 4

// >>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>
// VIBRATION + TILT (ENHANCED ANTI-THEFT)
// GPIO35 is input-only; we use analogRead for vibration.
// TILT sensors: GPIO34 (VN) and GPIO36 (VP/SVP), both input-only.
#define VIB_SENSOR_PIN 35
#define TILT_PIN_LR    34               // left-right  (VN)
#define TILT_PIN_FB    36               // front-back  (VP/SVP)
#define TILT_ACTIVE_LEVEL LOW            // set HIGH if your wiring is opposite

inline bool tiltLRActive() { return digitalRead(TILT_PIN_LR) == TILT_ACTIVE_LEVEL; }
inline bool tiltFBActive() { return digitalRead(TILT_PIN_FB) == TILT_ACTIVE_LEVEL; }
inline bool isTiltActive() { return tiltLRActive() || tiltFBActive(); }

// Sampling + thresholds
const unsigned long VIB_SAMPLE_MS         = 20;      // sample every 20ms (50Hz)
int  VIB_STRONG_DELTA                     = 900;     // strong impact delta from EMA baseline (0..4095)
int  VIB_MODERATE_DELTA                   = 550;     // moderate threshold (bump filter)

// Anti-theft classification windows
const unsigned long THEFT_BURST_WINDOW_MS = 5000;    // 3 strong impacts in 5s => theft
const int           THEFT_BURST_COUNT     = 3;
const unsigned long THEFT_SUSTAIN_MS      = 1200;    // >= strong for 1.2s while tilt => theft
const unsigned long DOOR_SLAM_GRACE_MS    = 800;     // strong hit within this of door edge => door slam
const unsigned long VIB_ALARM_DURATION_MS = 30000;   // 30s alert window

// Vibration state
bool            vibBaselineInit        = false;
int             vibBaseline            = 0;          // EMA baseline
unsigned long   lastVibSampleTime      = 0;
unsigned long   vibStrongStart         = 0;          // when delta first exceeded strong
unsigned long   vibWindowStart         = 0;
int             vibStrongCount         = 0;

// Alarm state (priority over door-open alarm)
volatile bool   vibrationAlarmActive   = false;
unsigned long   vibrationAlarmUntil    = 0;
int             vibAlarmStep           = 0;
unsigned long   vibAlarmStepStart      = 0;

// Door edge correlation (to classify door slam)
unsigned long   lastDoorEdgeTime       = 0;
int             lastDoorEdgeLocker     = -1;
bool            lastDoorEdgeWasOpen    = false;      // true if became open, false if became closed

// Classification
enum TamperType { T_NONE=0, T_BUMP, T_DOOR_SLAM, T_TILT_ONLY, T_THEFT };
TamperType      lastTamper             = T_NONE;
bool            theftLatched           = false;      // prevent retriggering during alarm
// <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<

// WiFi credentials
//const char* ssid = "KAWAII";
//const char* password = "mxUge7mq";

const char* ssid = "ENOBIOWIFI";
const char* password = "PLDTWIFIy9qkc?";

// PHP API server URL
const char* server_url = "http://192.168.1.110/kandado/api/locker_api.php";

WebServer server(80);
HardwareSerial ScannerSerial(1);

// ---------------- Locker State ----------------
String currentCodes[NUM_LOCKERS];
bool codeUsed[NUM_LOCKERS];
bool doorUnlocked[NUM_LOCKERS];
bool doorWasOpen[NUM_LOCKERS];
bool doorAlertShown[NUM_LOCKERS];
unsigned long doorOpenTime[NUM_LOCKERS];
unsigned long lastBeepTime[NUM_LOCKERS];
volatile bool autoUnlockRequested[NUM_LOCKERS] = {false};
String lastDisplayLine1 = "";
String lastDisplayLine2 = "";
unsigned long displayMessageTime = 0;
unsigned long displayMessageDuration = 0; // dynamic per message

// ---------------- Fetch interval ----------------
const unsigned long FETCH_INTERVAL_MS = 2000;
unsigned long lastFetchTime = 0;

// ---------------- Queue for marking QR used ----------------
QueueHandle_t markQRQueue;
const int MARK_QR_QUEUE_SIZE = 10;

// ---------------- Single global door-alarm settings ----------------
const unsigned long DOOR_ALERT_AFTER_MS = 60000; // 60s grace before alarm
int alarmStep = 0;
unsigned long alarmStepStart = 0;
// LATCH: once any door becomes overdue, keep alarm on until ALL doors are closed
bool globalAlarmActive = false;

// ---------------- RS485 ----------------
void rs485Transmit() { digitalWrite(RS485_DE_RE, HIGH); delayMicroseconds(300); }
void rs485Receive()  { digitalWrite(RS485_DE_RE, LOW);  delayMicroseconds(300); }

// ---------------- Buzzer ----------------
void beepBuzzer(int duration){
  digitalWrite(BUZZER_PIN, HIGH);
  delay(duration);
  digitalWrite(BUZZER_PIN, LOW);
}

// error / invalid / expired patterns
void errorBeep(){ beepBuzzer(100); delay(100); beepBuzzer(100); }
void beepInvalidCode(){ for(int i=0;i<2;i++){ beepBuzzer(100); delay(100);} }
void beepExpiredCode(){ for(int i=0;i<3;i++){ beepBuzzer(100); delay(100);} }

// ---------------- Generate 6-digit QR ----------------
String generateCode(){ String code=""; for(int i=0;i<6;i++) code += String(random(0,10)); return code; }

// ---------------- Display ----------------
void sendDisplayMessage(const String& line1, const String& line2 = "", unsigned long duration = 3000) {
  if (line1 != lastDisplayLine1 || line2 != lastDisplayLine2) {
    if (line2.length() > 0) {
      Serial2.print(String("D:") + line1 + "|" + line2 + "\n");
    } else {
      Serial2.print(String("D:") + line1 + "\n");
    }
    Serial2.flush();

    Serial.printf("[TFT] %s | %s\n", line1.c_str(), line2.c_str());

    lastDisplayLine1 = line1;
    lastDisplayLine2 = line2;
  }
  displayMessageTime = millis();
  displayMessageDuration = duration;
}

void displayDefaultMessage(){
  if (lastDisplayLine1 != "Locker System" || lastDisplayLine2 != "Ready for Use") {
    sendDisplayMessage("Locker System", "Ready for Use", 0); // persistent
  }
}

// ---------------- Slave2 LED ----------------
void sendLockerStatusToSlave2(int locker, bool occupied){
  String msg = "STATUS:" + String(locker) + ":" + (occupied ? "1" : "0") + "\n";
  Serial2.print(msg);
  Serial2.flush();
  Serial.printf("Sent to Slave2: %s", msg.c_str());
}

// ---------------- Async Mark QR Used Task ----------------
void markQRUsedTask(void * parameter){
  while(true){
    String codeToMark;
    if(xQueueReceive(markQRQueue, &codeToMark, portMAX_DELAY) == pdTRUE){
      if(WiFi.status() == WL_CONNECTED){
        HTTPClient http;
        String url = String(server_url) + "?used=" + codeToMark + "&secret=MYSECRET123";
        http.begin(url);
        int httpResponseCode = http.GET();
        if(httpResponseCode == 200){
          Serial.println("QR marked as used on server: " + codeToMark);
        } else {
          Serial.printf("Failed to mark QR (%s), HTTP: %d\n", codeToMark.c_str(), httpResponseCode);
        }
        http.end();
      } else {
        Serial.println("WiFi not connected, cannot mark QR used: " + codeToMark);
      }
    }
  }
}

void markQRUsed(const String& code){
  if(!code.isEmpty()){
    if(xQueueSend(markQRQueue, &code, 0) != pdTRUE){
      Serial.println("Mark QR queue full, dropping code: " + code);
    }
  }
}

// ---------------- Unlock locker ----------------
void unlock(int locker, bool isAdmin = false, bool resetLocker=false){
  digitalWrite(RELAY_PINS[locker], LOW);
  delay(50);
  beepBuzzer(500);          // accept/unlock: one long beep
  delay(1300);
  digitalWrite(RELAY_PINS[locker], HIGH);

  if(!isAdmin){
    doorUnlocked[locker] = true;
    sendLockerStatusToSlave2(locker, true);
    sendDisplayMessage("Locker " + String(locker + 1), "Opened by User", 5000);
  }
  else if(resetLocker){
    if(!currentCodes[locker].isEmpty()) markQRUsed(currentCodes[locker]);
    currentCodes[locker] = "";
    codeUsed[locker] = true;
    doorUnlocked[locker] = false;
    sendLockerStatusToSlave2(locker, false);
    sendDisplayMessage("Locker " + String(locker + 1), "Admin Reset Done", 3000);
  }
  else {
    doorUnlocked[locker] = true;
    sendLockerStatusToSlave2(locker, true);
    sendDisplayMessage("Locker " + String(locker + 1), "Opened by Admin", 5000);
  }
}

bool isQRValid(int locker){ return !currentCodes[locker].isEmpty() && !codeUsed[locker]; }

// ---------------- HTTP QR Generation ----------------
void handleGenerateQR(){
  if(!server.hasArg("locker")){ server.send(400, "text/plain", "Missing locker param"); return; }
  int locker = server.arg("locker").toInt();
  if(locker < 0 || locker >= NUM_LOCKERS){ server.send(400, "text/plain", "Invalid locker number"); return; }

  if(isQRValid(locker)){ server.send(403, "text/plain", "This locker already has an active QR."); return; }

  currentCodes[locker] = generateCode();
  codeUsed[locker] = false;
  doorUnlocked[locker] = false;
  autoUnlockRequested[locker] = true;
  sendLockerStatusToSlave2(locker, true);

  String selfHost = WiFi.getHostname() ? WiFi.getHostname() : "locker-esp32";
  String url = "http://" + selfHost + ".local/unlock?locker=" + String(locker) + "&code=" + currentCodes[locker];

  String json = "{\"code\":\"" + currentCodes[locker] + "\",\"url\":\"" + url + "\"}";
  server.send(200, "application/json", json);

  sendDisplayMessage("Locker " + String(locker + 1), "Reserved", 3000); // privacy: no code on TFT
}

// ---------------- Admin Unlock via HTTP ----------------
void handleAdminUnlock() {
  if(!server.hasArg("locker")) { server.send(400, "text/plain", "Missing locker param"); return; }
  int locker = server.arg("locker").toInt();
  bool isAdmin = server.hasArg("admin") && server.arg("admin") == "1";
  bool resetLocker = server.hasArg("reset") && server.arg("reset") == "1";

  if(locker < 0 || locker >= NUM_LOCKERS) { server.send(400, "text/plain", "Invalid locker"); return; }

  unlock(locker, isAdmin, resetLocker);
  server.send(200, "application/json", "{\"success\":true}");
}

// ---------------- Notify server of tamper ----------------
// locker: -1 = cabinet/global (unknown locker), 0..NUM_LOCKERS-1 = index
void notifyTamper(const String& cause, int locker){
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  String url = String(server_url) + "?tamper=1&cause=" + cause + "&secret=MYSECRET123";
  if (locker >= 0 && locker < NUM_LOCKERS) {
    url += "&locker=" + String(locker + 1); // API expects 1..NUM_LOCKERS
  }
  http.begin(url);
  int code = http.GET();
  Serial.printf("[TAMPER-NOTIFY] cause=%s locker=%d http=%d\n", cause.c_str(), locker, code);
  http.end();
}


// ---------------- Fetch active QRs from server ----------------
void fetchActiveQRsFromServer(){
  if(WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  String url = String(server_url) + "?esp32=1&secret=MYSECRET123";
  http.begin(url);
  int httpCode = http.GET();

  if(httpCode == 200){
    String payload = http.getString();
    DynamicJsonDocument doc(2048);
    DeserializationError err = deserializeJson(doc, payload);
    if(!err){
      for(int i=0;i<NUM_LOCKERS;i++){
        int lockerNumber = i + 1;
        if(doc.containsKey(String(lockerNumber))){
          JsonObject lockerObj = doc[String(lockerNumber)];
          String status = lockerObj["status"] | "available";
          String code   = lockerObj["code"]   | "";

          if(status == "occupied" && code != ""){
            currentCodes[i] = code;
            codeUsed[i] = false;
            doorUnlocked[i] = false;
            sendLockerStatusToSlave2(i, true);
          } else {
            codeUsed[i] = true;
            currentCodes[i] = "";
            doorUnlocked[i] = false;
            sendLockerStatusToSlave2(i, false);
          }
        }
      }
    }
  }
  http.end();
}

// ---------------- Door alarm manager (3 beeps + 1s pause) ----------------
void runDoorOpenAlarm(int active){
  if (active <= 0) {
    digitalWrite(BUZZER_PIN, LOW);
    alarmStep = 0;
    return;
  }
  const unsigned long ON_MS  = 90;
  const unsigned long OFF_MS = 90;
  const unsigned long PAUSE_BETWEEN_TRIPLETS_MS = 1000;

  unsigned long now = millis();

  switch (alarmStep) {
    case 0: digitalWrite(BUZZER_PIN, HIGH); alarmStepStart = now; alarmStep = 1; break;
    case 1: if (now - alarmStepStart >= ON_MS)  { digitalWrite(BUZZER_PIN, LOW);  alarmStepStart = now; alarmStep = 2; } break;
    case 2: if (now - alarmStepStart >= OFF_MS) { digitalWrite(BUZZER_PIN, HIGH); alarmStepStart = now; alarmStep = 3; } break;
    case 3: if (now - alarmStepStart >= ON_MS)  { digitalWrite(BUZZER_PIN, LOW);  alarmStepStart = now; alarmStep = 4; } break;
    case 4: if (now - alarmStepStart >= OFF_MS) { digitalWrite(BUZZER_PIN, HIGH); alarmStepStart = now; alarmStep = 5; } break;
    case 5: if (now - alarmStepStart >= ON_MS)  { digitalWrite(BUZZER_PIN, LOW);  alarmStepStart = now; alarmStep = 6; } break;
    case 6: if (now - alarmStepStart >= PAUSE_BETWEEN_TRIPLETS_MS) { alarmStep = 0; } break;
  }
}

// >>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>
// VIBRATION ALARM (non-blocking 200ms ON / 200ms OFF)
void runVibrationAlarm(int active) {
  if (active <= 0) {
    digitalWrite(BUZZER_PIN, LOW);
    vibAlarmStep = 0;
    return;
  }

  const unsigned long ON_MS  = 200;
  const unsigned long OFF_MS = 200;
  unsigned long now = millis();

  switch (vibAlarmStep) {
    case 0: digitalWrite(BUZZER_PIN, HIGH); vibAlarmStepStart = now; vibAlarmStep = 1; break;
    case 1: if (now - vibAlarmStepStart >= ON_MS)  { digitalWrite(BUZZER_PIN, LOW); vibAlarmStepStart = now; vibAlarmStep = 2; } break;
    case 2: if (now - vibAlarmStepStart >= OFF_MS) { vibAlarmStep = 0; } break;
  }
}

// ---------------- Tamper classification helpers ----------------
void startTheftAlarm(const String& whichTilt) {
  vibrationAlarmActive = true;
  vibrationAlarmUntil  = millis() + VIB_ALARM_DURATION_MS;
  theftLatched         = true;
  lastTamper           = T_THEFT;

  // Show generic message (no LR/FB or side text)
  // CHANGED: make the message temporary for the same length as the alarm window
  sendDisplayMessage("THEFT ALERT", "FORCED ENTRY", VIB_ALARM_DURATION_MS);

  Serial.printf("[ALERT] THEFT: %s tilt + strong vibration -> 30s alarm\n", whichTilt.c_str());
  notifyTamper("theft", -1);
}

void recordDoorEdge(int locker, bool becameOpen) {
  lastDoorEdgeTime    = millis();
  lastDoorEdgeLocker  = locker;
  lastDoorEdgeWasOpen = becameOpen;
}

// Simple EMA baseline + delta detection
void sampleVibrationAndDetect() {
  unsigned long now = millis();
  if (now - lastVibSampleTime < VIB_SAMPLE_MS) return;
  lastVibSampleTime = now;

  int reading = analogRead(VIB_SENSOR_PIN); // 0..4095 on ESP32

  if (!vibBaselineInit) {
    vibBaseline = reading;
    vibBaselineInit = true;
    return;
  }

  // Exponential moving average baseline (1/32 smoothing)
  vibBaseline = (vibBaseline * 31 + reading) / 32;
  int delta = abs(reading - vibBaseline);

  bool tiltLR = tiltLRActive();
  bool tiltFB = tiltFBActive();
  bool tiltAny = tiltLR || tiltFB;

  // --- classify + counters ---
  // Maintain a burst window counter for "multiple strong hits"
  if (vibWindowStart == 0 || (now - vibWindowStart) > THEFT_BURST_WINDOW_MS) {
    vibWindowStart = now;
    vibStrongCount = 0;
  }

  // Track sustained strong duration while tilt is active
  if (delta >= VIB_STRONG_DELTA && tiltAny) {
    if (vibStrongStart == 0) vibStrongStart = now;
  } else {
    vibStrongStart = 0;
  }

  bool nearDoorEdge = (now - lastDoorEdgeTime) <= DOOR_SLAM_GRACE_MS;

  // Strong single impact?
  if (delta >= VIB_STRONG_DELTA) {
    vibStrongCount++;

    // Door slam: strong impact very close to door open/close change
    if (nearDoorEdge) {
      lastTamper = T_DOOR_SLAM;
      Serial.printf("[TAMPER] Door slam (locker %d, %s)\n", lastDoorEdgeLocker + 1, lastDoorEdgeWasOpen ? "open" : "close");
      // No alarm, just info; avoid spurious theft trigger on slams
     notifyTamper("door_slam", lastDoorEdgeLocker);  // 0-based index or -1 if unknown
      return;
    }

    // If no tilt with the hit => likely bump, ignore
    if (!tiltAny) {
      lastTamper = T_BUMP;
      // Optional: log small/moderate impacts
      // notifyTamper("bump"); // usually noisy; keep disabled or enable if needed
      return;
    }

    // With tilt + strong hit: evaluate theft conditions
    // Condition A: >= THEFT_BURST_COUNT strong hits within window
    if (!vibrationAlarmActive && !theftLatched && vibStrongCount >= THEFT_BURST_COUNT) {
      String which = (tiltLR && tiltFB) ? "LR + FB" : (tiltLR ? "Left/Right" : "Front/Back");
      startTheftAlarm(which);
      return;
    }
  } else if (delta >= VIB_MODERATE_DELTA && !tiltAny) {
    // moderate bump without tilt -> ignore
    lastTamper = T_BUMP;
  }

  // Condition B: sustained strong vibration while tilt active
  if (!vibrationAlarmActive && !theftLatched && vibStrongStart > 0 && (now - vibStrongStart) >= THEFT_SUSTAIN_MS && tiltAny) {
    String which = (tiltLR && tiltFB) ? "LR + FB" : (tiltLR ? "Left/Right" : "Front/Back");
    startTheftAlarm(which);
    return;
  }

  // Tilt only, no strong vibration: track but do nothing
  if (tiltAny && delta < VIB_STRONG_DELTA) {
    lastTamper = T_TILT_ONLY;
  }
}
// <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<


// ---------------- Setup ----------------
void setup(){
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, 16, 17);
  ScannerSerial.begin(9600, SERIAL_8N1, RS485_RX, RS485_TX);

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(RS485_DE_RE, OUTPUT);
  rs485Receive();

  // Sensors: input-only pins (no internal pulls on 34/35/36/39; require external pull resistors for tilt)
  pinMode(VIB_SENSOR_PIN, INPUT);
  pinMode(TILT_PIN_LR,    INPUT);
  pinMode(TILT_PIN_FB,    INPUT);

  // quick baseline warmup for vibration
  int acc = 0;
  for (int i=0;i<16;i++){ acc += analogRead(VIB_SENSOR_PIN); delay(5); }
  vibBaseline = acc / 16;
  vibBaselineInit = true;

  for(int i=0;i<NUM_LOCKERS;i++){
    pinMode(RELAY_PINS[i], OUTPUT);
    digitalWrite(RELAY_PINS[i], HIGH);
    pinMode(LIGHT_RELAY_PINS[i], OUTPUT);
    pinMode(DOOR_SENSOR_PINS[i], INPUT_PULLUP);
    codeUsed[i] = true;
    doorUnlocked[i] = false;
    doorWasOpen[i] = false;
    doorAlertShown[i] = false;
    doorOpenTime[i] = 0;
    lastBeepTime[i] = millis();
  }

  randomSeed(analogRead(0));
  displayDefaultMessage();

  WiFi.setHostname("locker-esp32");
  WiFi.begin(ssid, password);
  while(WiFi.status() != WL_CONNECTED) delay(300);

  if(MDNS.begin("locker-esp32")){
    MDNS.addService("http", "tcp", 80);
  }

  fetchActiveQRsFromServer();

  for(int i=0;i<NUM_LOCKERS;i++){
    bool doorOpen = digitalRead(DOOR_SENSOR_PINS[i]) == HIGH;
    doorWasOpen[i] = doorOpen;
    doorOpenTime[i] = doorOpen ? millis() : 0;
    doorAlertShown[i] = false;
    lastBeepTime[i] = millis();
    digitalWrite(LIGHT_RELAY_PINS[i], doorOpen ? LOW : HIGH);
  }

  markQRQueue = xQueueCreate(MARK_QR_QUEUE_SIZE, sizeof(String));
  if(markQRQueue != NULL){
    xTaskCreatePinnedToCore(markQRUsedTask, "MarkQRTask", 4096, NULL, 1, NULL, 1);
  }

  server.on("/generate", handleGenerateQR);
  server.on("/unlock", handleAdminUnlock);
  server.begin();
}

// ---------------- Loop ----------------
void loop(){
  server.handleClient();

  if(millis() - lastFetchTime >= FETCH_INTERVAL_MS){
    fetchActiveQRsFromServer();
    lastFetchTime = millis();
  }

  for(int i=0;i<NUM_LOCKERS;i++){
    if(autoUnlockRequested[i]){ unlock(i); autoUnlockRequested[i] = false; }
  }

  // --- Door state & single global alarm (with 60s grace + latch) ---
  int overdueCount = 0;
  bool anyOpenNow = false;

  for(int i=0;i<NUM_LOCKERS;i++){
    bool doorOpen = digitalRead(DOOR_SENSOR_PINS[i]) == HIGH;
    anyOpenNow |= doorOpen;

    // drive per-door light
    digitalWrite(LIGHT_RELAY_PINS[i], doorOpen ? LOW : HIGH);

    if(doorOpen && !doorWasOpen[i]){
      doorWasOpen[i] = true;
      doorOpenTime[i] = millis();
      doorAlertShown[i] = false;
      lastBeepTime[i] = millis();
      recordDoorEdge(i, true);   // door became open
    } else if(!doorOpen && doorWasOpen[i]){
      doorWasOpen[i] = false;
      doorAlertShown[i] = false;
      displayDefaultMessage();
      recordDoorEdge(i, false);  // door became closed
    }

    // Count doors that exceeded the grace period and show message once
    if(doorWasOpen[i] && (millis() - doorOpenTime[i] >= DOOR_ALERT_AFTER_MS)){
      if(!doorAlertShown[i]){
        sendDisplayMessage("Locker " + String(i + 1), "Please Close Door", 5000);
        doorAlertShown[i] = true;
      }
      overdueCount++;
    }
  }

  // Latch ON when any door becomes overdue
  if (!globalAlarmActive && overdueCount > 0) {
    globalAlarmActive = true;
  }
  // Latch OFF only when ALL doors are closed
  if (globalAlarmActive && !anyOpenNow) {
    globalAlarmActive = false;
  }

  // >>> VIBRATION/ANTI-THEFT: sample and detect
  sampleVibrationAndDetect();

  // Turn off vibration alarm after 30s window
  if (vibrationAlarmActive && millis() >= vibrationAlarmUntil) {
    vibrationAlarmActive = false;
    digitalWrite(BUZZER_PIN, LOW);
    vibAlarmStep = 0;
    theftLatched = false; // allow retrigger after window
    Serial.println("[ALERT] Tilt+Vibration alarm window ended");
  }

  // Drive the buzzer:
  //   - If theft/tamper alarm is active, it takes priority for 30s.
  //   - Else, use the door-open alarm (latched).
  if (vibrationAlarmActive) {
    runVibrationAlarm(1);
  } else {
    runDoorOpenAlarm((globalAlarmActive || overdueCount > 0) ? 1 : 0);
  }

  // Restore default screen if a temporary message timed out
  if(displayMessageDuration > 0 && millis() - displayMessageTime > displayMessageDuration)
    displayDefaultMessage();

  // ---------------- Scanner Input ----------------
  while(ScannerSerial.available()){
    String input = ScannerSerial.readStringUntil('\n');
    input.trim();

    bool matched = false;
    bool expired = false;
    int matchedLocker = -1;

    for(int i=0;i<NUM_LOCKERS;i++){
      if(currentCodes[i] == input){
        matchedLocker = i;
        if(isQRValid(i)){
          matched = true;
        } else {
          expired = true;
        }
        break;
      }
    }

    if(matched && matchedLocker != -1){
      unlock(matchedLocker);
      sendDisplayMessage("Locker " + String(matchedLocker + 1), "QR Code Accepted", 3000);
      rs485Transmit();
      ScannerSerial.println("OK");
      ScannerSerial.flush();
      rs485Receive();
    } else {
      rs485Transmit();
      ScannerSerial.println("ERR");
      ScannerSerial.flush();
      rs485Receive();

      if(expired){
        sendDisplayMessage("Locker System", "QR Expired or Used", 3000);
        beepExpiredCode();
      } else {
        sendDisplayMessage("Locker System", "QR Invalid Code", 3000);
        beepInvalidCode();
      }
    }

    delay(5);
  }

  // ---------------- Manual Code Entry from Slave1 ----------------
  while (Serial2.available()) {
    String input = Serial2.readStringUntil('\n');
    input.trim();

    if (input.startsWith("ENTER:")) {
        input = input.substring(6);

        bool matched = false;
        bool expired = false;
        int matchedLocker = -1;

        for (int i = 0; i < NUM_LOCKERS; i++) {
            if (currentCodes[i] == input) {
                matchedLocker = i;
                if (isQRValid(i)) matched = true;
                else expired = true;
                break;
            }
        }

        if(matched && matchedLocker != -1){
          unlock(matchedLocker);
          sendDisplayMessage("Locker " + String(matchedLocker + 1), "Code Accepted", 3000);
          Serial2.println("Accepted");
        } else {
          Serial2.println("Invalid Code");
          if(expired){  
            sendDisplayMessage("Locker System", "Code Expired or Used", 3000);
            beepExpiredCode();
          } else {
            sendDisplayMessage("Locker System", "Invalid Code", 3000);
            beepInvalidCode();
          }
        }
    }
 }
}
