// Automated curtain: ESP32 + 28BYJ-48/ULN2003, controlled by Alexa.
//
// Internal convention: position 0 = fully CLOSED,
//                      position totalSteps = fully OPEN.

#include <Arduino.h>
#include <AccelStepper.h>
#include <Espalexa.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_bt.h>
#include <esp_pm.h>

#include "config.h"

// ---------------------------------------------------------------------
//  State
// ---------------------------------------------------------------------

enum class Mode { Idle, Moving, Calibrating };

// IN1-IN3-IN2-IN4 is the correct 28BYJ-48 sequence for AccelStepper.
// Reversing the pin order reverses the rotation direction.
#if INVERT_MOTOR_DIRECTION
AccelStepper stepper(AccelStepper::HALF4WIRE, PIN_IN4, PIN_IN2, PIN_IN3, PIN_IN1);
#else
AccelStepper stepper(AccelStepper::HALF4WIRE, PIN_IN1, PIN_IN3, PIN_IN2, PIN_IN4);
#endif

Preferences prefs;
WebServer server(80);
Espalexa espalexa;
EspalexaDevice *alexaDevice = nullptr;

Mode mode = Mode::Idle;
long totalSteps = DEFAULT_TOTAL_STEPS;
int calibrationDir = 1;  // +1 = opening, -1 = closing

// ---------------------------------------------------------------------
//  Power management
// ---------------------------------------------------------------------
// With automatic light sleep the chip sleeps whenever every task is idle.
// The motor needs steady step timing, so a lock blocks light sleep (and
// frequency scaling) for as long as it runs.

esp_pm_lock_handle_t motorPmLock = nullptr;
bool motorPmLockHeld = false;

void setupPowerManagement() {
#if ENABLE_LIGHT_SLEEP
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = CPU_FREQ_MHZ;
  pm.min_freq_mhz = CPU_MIN_FREQ_MHZ;
  pm.light_sleep_enable = true;
  esp_err_t err = esp_pm_configure(&pm);
  if (err == ESP_OK) {
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "motor", &motorPmLock);
    Serial.println("[power] automatic light sleep on");
  } else {
    Serial.printf("[power] light sleep unavailable (%s)\n", esp_err_to_name(err));
  }
#endif
}

void setMode(Mode m) {
  mode = m;
  bool needAwake = m != Mode::Idle;
  if (!motorPmLock || needAwake == motorPmLockHeld) return;
  if (needAwake) esp_pm_lock_acquire(motorPmLock);
  else esp_pm_lock_release(motorPmLock);
  motorPmLockHeld = needAwake;
}

// ---------------------------------------------------------------------
//  Persistence (NVS)
// ---------------------------------------------------------------------

void saveTotalSteps() { prefs.putLong("total", totalSteps); }
void savePosition() { prefs.putLong("pos", stepper.currentPosition()); }

void loadState() {
  prefs.begin("curtain", false);
  totalSteps = prefs.getLong("total", DEFAULT_TOTAL_STEPS);
  if (totalSteps <= 0) totalSteps = DEFAULT_TOTAL_STEPS;
  long pos = constrain((long)prefs.getLong("pos", 0), 0L, totalSteps);
  stepper.setCurrentPosition(pos);
  Serial.printf("[state] total steps=%ld position=%ld\n", totalSteps, pos);
}

// ---------------------------------------------------------------------
//  Motor
// ---------------------------------------------------------------------

// Open fraction (0.0 = closed, 1.0 = open) <-> Alexa value (0..255).
uint8_t alexaValueForPosition(long pos) {
  float openFraction = (float)pos / (float)totalSteps;
  float onFraction = INVERT_ON_OFF ? 1.0f - openFraction : openFraction;
  return (uint8_t)roundf(constrain(onFraction, 0.0f, 1.0f) * 255.0f);
}

void syncAlexa() {
  if (alexaDevice) alexaDevice->setValue(alexaValueForPosition(stepper.currentPosition()));
}

void moveTo(long target) {
  if (mode == Mode::Calibrating) {
    Serial.println("[motor] ignored: calibration in progress");
    return;
  }
  target = constrain(target, 0L, totalSteps);
  if (target == stepper.currentPosition()) return;
  Serial.printf("[motor] moving from %ld to %ld\n", stepper.currentPosition(), target);
  stepper.enableOutputs();
  stepper.moveTo(target);
  setMode(Mode::Moving);
}

void openCurtain() { moveTo(totalSteps); }
void closeCurtain() { moveTo(0); }

// Stops the motor wherever it is and saves the position.
void stopMotor() {
  stepper.setCurrentPosition(stepper.currentPosition());  // clears speed and target
  stepper.disableOutputs();
  setMode(Mode::Idle);
  savePosition();
  syncAlexa();
  Serial.printf("[motor] stopped at %ld\n", stepper.currentPosition());
}

// ---------------------------------------------------------------------
//  Calibration
// ---------------------------------------------------------------------
// 1st button press: the motor runs toward the side opposite the current
//    state (if mostly open, it closes; if mostly closed, it opens).
// 2nd press: stops, and the counted steps become the new total travel.

long calibrationStart = 0;

void startCalibration() {
  calibrationDir = (stepper.currentPosition() * 2 >= totalSteps) ? -1 : 1;
  calibrationStart = stepper.currentPosition();
  stepper.enableOutputs();
  stepper.setSpeed(calibrationDir * MOTOR_MAX_SPEED);
  setMode(Mode::Calibrating);
  Serial.printf("[calibration] started, %s. Press the button again at the end of travel.\n",
                calibrationDir > 0 ? "opening" : "closing");
}

void finishCalibration() {
  long counted = labs(stepper.currentPosition() - calibrationStart);
  stepper.disableOutputs();
  setMode(Mode::Idle);
  digitalWrite(PIN_LED, LOW);

  if (counted < 100) {
    Serial.printf("[calibration] cancelled: only %ld steps\n", counted);
    stepper.setCurrentPosition(constrain(stepper.currentPosition(), 0L, totalSteps));
    savePosition();
    syncAlexa();
    return;
  }
  totalSteps = counted;
  stepper.setCurrentPosition(calibrationDir > 0 ? totalSteps : 0);
  saveTotalSteps();
  savePosition();
  syncAlexa();
  Serial.printf("[calibration] done: %ld steps, curtain %s\n", totalSteps,
                calibrationDir > 0 ? "open" : "closed");
}

// ---------------------------------------------------------------------
//  Button
// ---------------------------------------------------------------------
// - Short press while idle: starts calibration.
// - Any press while the motor runs: stops it (and ends calibration).
// - Hold for WIFI_RESET_HOLD_MS: erases WiFi and restarts into the portal.

bool buttonDown = false;
bool pressHandled = false;
unsigned long pressedAt = 0;
unsigned long lastChange = 0;

void handleButton() {
  bool down = digitalRead(PIN_BUTTON) == LOW;
  unsigned long now = millis();
  if (down != buttonDown && now - lastChange > 40) {  // debounce
    lastChange = now;
    buttonDown = down;
    if (down) {
      pressedAt = now;
      pressHandled = false;
      if (mode == Mode::Calibrating) {
        finishCalibration();
        pressHandled = true;
      } else if (mode == Mode::Moving) {
        stopMotor();
        pressHandled = true;
      }
    } else if (!pressHandled && now - pressedAt < 1000) {
      startCalibration();
    }
  }
  if (buttonDown && !pressHandled && now - pressedAt > WIFI_RESET_HOLD_MS) {
    pressHandled = true;
    Serial.println("[wifi] erasing credentials and restarting");
    WiFiManager wm;
    wm.resetSettings();
    delay(500);
    ESP.restart();
  }
}

// ---------------------------------------------------------------------
//  Alexa and HTTP
// ---------------------------------------------------------------------

// Called by Alexa: "turn on", "turn off" or "set curtain to 50%".
void onAlexa(EspalexaDevice *d) {
  if (!d) return;
  float onFraction = d->getValue() / 255.0f;  // 0 when off
  float openFraction = INVERT_ON_OFF ? 1.0f - onFraction : onFraction;
  Serial.printf("[alexa] value=%u -> %.0f%% open\n", d->getValue(), openFraction * 100);
  moveTo(lroundf(openFraction * totalSteps));
}

const char *modeName() {
  switch (mode) {
    case Mode::Moving: return "moving";
    case Mode::Calibrating: return "calibrating";
    default: return "idle";
  }
}

void sendStatus() {
  char json[200];
  snprintf(json, sizeof(json),
           "{\"mode\":\"%s\",\"position\":%ld,\"total_steps\":%ld,\"open_pct\":%ld,"
           "\"invert_on_off\":%s}",
           modeName(), stepper.currentPosition(), totalSteps,
           lroundf(100.0f * stepper.currentPosition() / totalSteps),
           INVERT_ON_OFF ? "true" : "false");
  server.send(200, "application/json", json);
}

void setupHttp() {
  server.on("/status", HTTP_GET, sendStatus);
  server.on("/open", HTTP_GET, [] { openCurtain(); sendStatus(); });
  server.on("/close", HTTP_GET, [] { closeCurtain(); sendStatus(); });
  server.on("/stop", HTTP_GET, [] {
    if (mode == Mode::Calibrating) finishCalibration();
    else if (mode == Mode::Moving) stopMotor();
    sendStatus();
  });
  // /steps?value=12345 sets the total travel without calibrating.
  // Add &position=open or &position=closed to say where the curtain is now.
  server.on("/steps", HTTP_GET, [] {
    long v = server.arg("value").toInt();
    if (mode != Mode::Idle || v < 100) {
      server.send(400, "text/plain", "Use /steps?value=N with N >= 100 while the curtain is idle.\n");
      return;
    }
    totalSteps = v;
    String where = server.arg("position");
    long pos = where == "open" ? totalSteps
             : where == "closed" ? 0
             : constrain(stepper.currentPosition(), 0L, totalSteps);
    stepper.setCurrentPosition(pos);
    saveTotalSteps();
    savePosition();
    syncAlexa();
    sendStatus();
  });
}

// ---------------------------------------------------------------------
//  setup / loop
// ---------------------------------------------------------------------

void setup() {
  // Power saving: lower CPU clock and fully shut down Bluetooth (unused).
#if !ENABLE_LIGHT_SLEEP
  setCpuFrequencyMhz(CPU_FREQ_MHZ);  // otherwise frequency scaling handles it
#endif
  btStop();
  esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);

  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  stepper.setMaxSpeed(MOTOR_MAX_SPEED);
  stepper.setAcceleration(MOTOR_ACCELERATION);
  stepper.disableOutputs();  // coils off while idle (keeps the motor cool)
  loadState();

  WiFiManager wm;
  wm.setConfigPortalTimeout(300);
  WiFi.setHostname("curtain");
  if (!wm.autoConnect(CONFIG_AP_NAME, CONFIG_AP_PASSWORD)) {
    Serial.println("[wifi] not connected, restarting");
    ESP.restart();
  }
  WiFi.setSleep(WIFI_POWER_SAVE);  // modem sleep between beacons (light sleep needs it)
  setupPowerManagement();
  Serial.printf("[wifi] connected, IP %s\n", WiFi.localIP().toString().c_str());

  setupHttp();
  // Routes that are not ours go to the Alexa API (as in the library's
  // EspalexaWithWebServer example).
  server.onNotFound([] {
    if (!espalexa.handleAlexaApiCall(server.uri(), server.arg(0))) {
      server.send(404, "text/plain", "Not found");
    }
  });
  alexaDevice = new EspalexaDevice(ALEXA_DEVICE_NAME, onAlexa, EspalexaDeviceType::dimmable,
                                   alexaValueForPosition(stepper.currentPosition()));
  espalexa.addDevice(alexaDevice);
  espalexa.begin(&server);  // also calls server.begin()
}

unsigned long lastBlink = 0;

void loop() {
  switch (mode) {
    case Mode::Moving:
      if (!stepper.run()) {  // reached the target
        stepper.disableOutputs();
        setMode(Mode::Idle);
        savePosition();
        syncAlexa();
        Serial.printf("[motor] arrived at %ld\n", stepper.currentPosition());
      }
      break;
    case Mode::Calibrating:
      stepper.runSpeed();
      if (millis() - lastBlink > 250) {
        lastBlink = millis();
        digitalWrite(PIN_LED, !digitalRead(PIN_LED));
      }
      if (labs(stepper.currentPosition() - calibrationStart) >= CALIBRATION_MAX_STEPS) {
        Serial.println("[calibration] safety limit reached");
        finishCalibration();
      }
      break;
    case Mode::Idle:
      break;
  }

  handleButton();
  espalexa.loop();

  // While stopped, yield so the CPU can idle (or light sleep). Never while the
  // motor runs: it needs run()/runSpeed() called as often as possible.
  if (mode == Mode::Idle) delay(IDLE_LOOP_DELAY_MS);
}
