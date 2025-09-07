// ESP32 Ultrasonic Sensor + LED Brightness (PWM fade)
// LED on GPIO2 fades brighter when object is close, dimmer when far

const int TRIG_PIN = 5;     // Trigger pin
const int ECHO_PIN = 18;    // Echo pin
const int LED_PIN  = 2;     // LED pin (D2)

// Distance range mapping
const float MIN_DIST = 5.0;     // 5 cm -> max brightness
const float MAX_DIST = 100.0;   // 100 cm -> off

// PWM settings
const int PWM_CHANNEL = 0;
const int PWM_FREQ = 5000;
const int PWM_RES = 8;          // 8-bit resolution (0–255)

const unsigned long ECHO_TIMEOUT_US = 35000UL;

float readOneCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(3);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  unsigned long dur = pulseIn(ECHO_PIN, HIGH, ECHO_TIMEOUT_US);
  if (dur == 0) return NAN;

  return dur / 58.0f; // cm
}

void setup() {
  Serial.begin(115200);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  digitalWrite(TRIG_PIN, LOW);

  // Setup LED PWM
  ledcSetup(PWM_CHANNEL, PWM_FREQ, PWM_RES);
  ledcAttachPin(LED_PIN, PWM_CHANNEL);

  Serial.println("\nESP32 Ultrasonic LED Fader Ready");
}

void loop() {
  float distance = readOneCm();

  if (isnan(distance)) {
    Serial.println("No echo (out of range)");
    ledcWrite(PWM_CHANNEL, 0); // LED off
  } else {
    Serial.printf("Distance: %.1f cm\n", distance);

    // Clamp distance between MIN_DIST and MAX_DIST
    if (distance < MIN_DIST) distance = MIN_DIST;
    if (distance > MAX_DIST) distance = MAX_DIST;

    // Map distance to brightness (close = brighter)
    int brightness = map(distance, MAX_DIST, MIN_DIST, 0, 255);

    // Set LED brightness
    ledcWrite(PWM_CHANNEL, brightness);
  }

  delay(100);
}
