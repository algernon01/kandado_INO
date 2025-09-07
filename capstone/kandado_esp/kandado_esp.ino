#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>

// ---------------- Constants ----------------
#define NUM_LOCKERS 4
const int RELAY_PINS[NUM_LOCKERS]      = {25, 26, 27, 14};
const int LIGHT_RELAY_PINS[NUM_LOCKERS]= {15, 2, 5, 22};
const int DOOR_SENSOR_PINS[NUM_LOCKERS]= {33, 32, 21, 23};
#define BUZZER_PIN 13
#define RS485_RX 19
#define RS485_TX 18
#define RS485_DE_RE 4

// WiFi credentials
const char* ssid = "KAWAII";
const char* password = "mxUge7mq";

// PHP API server URL
const char* server_url = "http://192.168.100.15/kandado/api/locker_api.php";  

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

// ---------------- RS485 ----------------
void rs485Transmit() { digitalWrite(RS485_DE_RE, HIGH); delayMicroseconds(300); }
void rs485Receive()  { digitalWrite(RS485_DE_RE, LOW);  delayMicroseconds(300); }

// ---------------- Buzzer ----------------
void beepBuzzer(int duration){
  digitalWrite(BUZZER_PIN, HIGH);
  delay(duration);
  digitalWrite(BUZZER_PIN, LOW);
}

// existing error beep (2 quick groups)
void errorBeep(){ beepBuzzer(100); delay(100); beepBuzzer(100); }

// Invalid (2 short) and Expired (3 short) patterns
void beepInvalidCode(){
  for(int i=0;i<2;i++){
    beepBuzzer(100);
    delay(100);
  }
}

void beepExpiredCode(){
  for(int i=0;i<3;i++){
    beepBuzzer(100);
    delay(100);
  }
}

// ---------------- Generate 6-digit QR ----------------
String generateCode(){ String code=""; for(int i=0;i<6;i++) code += String(random(0,10)); return code; }

// ---------------- Display ----------------
void sendDisplayMessage(const String& line1, const String& line2 = "", unsigned long duration = 3000) {
  if (line1 != lastDisplayLine1 || line2 != lastDisplayLine2) {
    // Direct update, no CLEAR, no blink
    if (line2.length() > 0) {
      Serial2.print("D:" + line1 + "|" + line2 + "\n");
    } else {
      Serial2.print("D:" + line1 + "\n");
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
  // Only update if the display is not already showing the default text
  if (lastDisplayLine1 != "Locker System" || lastDisplayLine2 != "Ready for Use") {
    sendDisplayMessage("Locker System", "Ready for Use", 0); // 0 = persistent until changed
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

// ---------------- Mark QR used (enqueue) ----------------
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
  // a single long beep for accepted/unlock
  beepBuzzer(500);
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

// ---------------- Check QR validity ----------------
bool isQRValid(int locker){
  return !currentCodes[locker].isEmpty() && !codeUsed[locker];
}

// ---------------- HTTP QR Generation ----------------
void handleGenerateQR(){
  if(!server.hasArg("locker")){ 
    server.send(400, "text/plain", "Missing locker param"); 
    return; 
  }
  int locker = server.arg("locker").toInt();
  if(locker < 0 || locker >= NUM_LOCKERS){ 
    server.send(400, "text/plain", "Invalid locker number"); 
    return; 
  }

  if(isQRValid(locker)){ 
    server.send(403, "text/plain", "This locker already has an active QR."); 
    return; 
  }

  currentCodes[locker] = generateCode();
  codeUsed[locker] = false;
  doorUnlocked[locker] = false;
  autoUnlockRequested[locker] = true;
  sendLockerStatusToSlave2(locker, true);

  String selfHost = WiFi.getHostname() ? WiFi.getHostname() : "locker-esp32";
  String url = "http://" + selfHost + ".local/unlock?locker=" + String(locker) + "&code=" + currentCodes[locker];

  String json = "{\"code\":\"" + currentCodes[locker] + "\",\"url\":\"" + url + "\"}";
  server.send(200, "application/json", json);

  // TFT display (privacy mode – do not show code)
  sendDisplayMessage("Locker " + String(locker + 1), "Reserved", 3000);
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

// ---------------- Setup ----------------
void setup(){
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, 16, 17);
  ScannerSerial.begin(9600, SERIAL_8N1, RS485_RX, RS485_TX);

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(RS485_DE_RE, OUTPUT);
  rs485Receive();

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

  for(int i=0;i<NUM_LOCKERS;i++){
    bool doorOpen = digitalRead(DOOR_SENSOR_PINS[i]) == HIGH;
    digitalWrite(LIGHT_RELAY_PINS[i], doorOpen ? LOW : HIGH);

    if(doorOpen && !doorWasOpen[i]){
      doorWasOpen[i] = true;
      doorOpenTime[i] = millis();
      doorAlertShown[i] = false;
      lastBeepTime[i] = millis();
    } else if(!doorOpen && doorWasOpen[i]){
      doorWasOpen[i] = false;
      doorAlertShown[i] = false;
      displayDefaultMessage();
    }

    if(doorWasOpen[i] && (millis() - doorOpenTime[i] >= 60000)){
      if(!doorAlertShown[i]){
        sendDisplayMessage("Locker " + String(i + 1), "Please Close Door", 5000);
        doorAlertShown[i] = true;
        lastBeepTime[i] = millis();
      }
      if(millis() - lastBeepTime[i] >= 500){
        for(int b=0;b<3;b++){
          digitalWrite(BUZZER_PIN, HIGH);
          delay(90);
          digitalWrite(BUZZER_PIN, LOW);
          if(b < 2) delay(90);
        }
        lastBeepTime[i] = millis();
      }
    }
  }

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
