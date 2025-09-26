/*
  ESP32: Short, one-shot beep on vibration
  - Buzzer on GPIO 15 (idle OFF)
  - Vibration sensor DO on GPIO 27
*/

const int BUZZER_PIN = 15;
const int VIB_DO_PIN = 27;

// true if your sensor's DO goes LOW when it detects vibration (common on SW-420 boards)
const bool TRIGGER_ACTIVE_LOW = true;

// Tuning
const uint16_t BEEP_MS       = 120;    // shorter beep
const uint16_t DEBOUNCE_US   = 15000;  // ignore edges <15 ms apart (filters chatter)
const uint16_t COOLDOWN_MS   = 900;    // min time between beeps
const uint16_t LOCKOUT_MS    = 250;    // extra ignore-time immediately after a beep

volatile unsigned long lastIsrUs = 0;
volatile bool alertRequested = false;

unsigned long lastBeepMs = 0;

void IRAM_ATTR vibISR() {
  unsigned long now = micros();
  if (now - lastIsrUs < DEBOUNCE_US) return;

  // One-shot on the active edge only; no need to read pin if we set the edge mode
  alertRequested = true;
  lastIsrUs = now;
}

void setup() {
  // Keep buzzer OFF from the very start
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // Most DO pins are open-collector with pull-up; this is safe for noise
  pinMode(VIB_DO_PIN, INPUT_PULLUP);

  // Use a single edge to avoid double-counting.
  attachInterrupt(
    digitalPinToInterrupt(VIB_DO_PIN),
    vibISR,
    TRIGGER_ACTIVE_LOW ? FALLING : RISING
  );

  Serial.begin(115200);
  Serial.println("Short-beep vibration alert ready.");
}

void beepOnce(uint16_t ms = BEEP_MS) {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(ms);
  digitalWrite(BUZZER_PIN, LOW);
}

void loop() {
  if (alertRequested) {
    noInterrupts();
    alertRequested = false;
    interrupts();

    unsigned long now = millis();
    // Apply cooldown + lockout so multiple hits don't smear into a long tone
    if (now - lastBeepMs >= (unsigned long)(COOLDOWN_MS)) {
      beepOnce();
      lastBeepMs = millis();          // mark the moment we finished beeping
    }
  }

  // Optional extra lockout guard (in case ISR fired during beep)
  if (millis() - lastBeepMs < LOCKOUT_MS) {
    // ignore anything during the lockout window
    noInterrupts();
    alertRequested = false;
    interrupts();
  }
}
