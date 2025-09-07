#include <WiFi.h>

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);

  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; ++i) {
    Serial.print(WiFi.SSID(i));
    Serial.print(" -> Channel: ");
    Serial.print(WiFi.channel(i));
    Serial.print(" -> ");
    Serial.println(WiFi.channel(i) <= 14 ? "2.4 GHz" : "5 GHz");
  }
}

void loop() {}
