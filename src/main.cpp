// Automated curtain: ESP32 + 28BYJ-48/ULN2003, controlled by Alexa.
//
// Internal convention: position 0 = fully CLOSED,
//                      position totalSteps = fully OPEN.

#include "config.h"

#if ALEXA_DEBUG_LOG
#define ESPALEXA_DEBUG  // the library then logs SSDP searches and API calls
#endif

#include <Arduino.h>
#include <AccelStepper.h>
#include <Espalexa.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_bt.h>
#include <esp_pm.h>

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
uint8_t speedPercent = DEFAULT_SPEED_PERCENT;  // 1..100, set by Alexa brightness

// ---------------------------------------------------------------------
//  Power management
// ---------------------------------------------------------------------
// With automatic light sleep the chip sleeps whenever every task is idle.
// The motor needs steady step timing, so a lock blocks light sleep (and
// frequency scaling) for as long as it runs.

esp_pm_lock_handle_t motorPmLock = nullptr;
bool motorPmLockHeld = false;
esp_pm_lock_handle_t discoveryPmLock = nullptr;

void setupPowerManagement() {
#if ENABLE_LIGHT_SLEEP
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = CPU_FREQ_MHZ;
  pm.min_freq_mhz = CPU_MIN_FREQ_MHZ;
  pm.light_sleep_enable = true;
  esp_err_t err = esp_pm_configure(&pm);
  if (err == ESP_OK) {
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "motor", &motorPmLock);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "discovery", &discoveryPmLock);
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

// Discovery window: Alexa finds devices with SSDP multicast (UDP port 1900).
// A sleeping radio only hears multicast at some router beacons and often
// misses it, so for a while the radio (no modem sleep) and the CPU (no light
// sleep) stay fully awake. Costs more power, so it closes by itself.
bool discoveryAwake = false;
unsigned long discoveryUntil = 0;

void openDiscoveryWindow(unsigned long seconds) {
  if (seconds == 0) return;
  discoveryUntil = millis() + seconds * 1000UL;
  if (!discoveryAwake) {
    discoveryAwake = true;
    if (discoveryPmLock) esp_pm_lock_acquire(discoveryPmLock);
    WiFi.setSleep(WIFI_PS_NONE);
  }
  Serial.printf("[alexa] discovery window open for %lu s: say \"Alexa, discover devices\" now\n",
                seconds);
}

void updateDiscoveryWindow() {
  if (!discoveryAwake || (long)(millis() - discoveryUntil) < 0) return;
  discoveryAwake = false;
  WiFi.setSleep(WIFI_POWER_SAVE);
  if (discoveryPmLock) esp_pm_lock_release(discoveryPmLock);
  Serial.println("[alexa] discovery window closed, power saving back on");
}

long discoverySecondsLeft() {
  return discoveryAwake ? (long)(discoveryUntil - millis()) / 1000 : 0;
}

// ---------------------------------------------------------------------
//  Persistence (NVS)
// ---------------------------------------------------------------------

void saveTotalSteps() { prefs.putLong("total", totalSteps); }
void savePosition() { prefs.putLong("pos", stepper.currentPosition()); }
void saveSpeed() { prefs.putUChar("speed", speedPercent); }

void loadState() {
  prefs.begin("curtain", false);
  totalSteps = prefs.getLong("total", DEFAULT_TOTAL_STEPS);
  if (totalSteps <= 0) totalSteps = DEFAULT_TOTAL_STEPS;
  long pos = constrain((long)prefs.getLong("pos", 0), 0L, totalSteps);
  stepper.setCurrentPosition(pos);
  speedPercent = constrain(prefs.getUChar("speed", DEFAULT_SPEED_PERCENT), 1, 100);
  Serial.printf("[state] total steps=%ld position=%ld speed=%u%%\n", totalSteps, pos,
                speedPercent);
}

// ---------------------------------------------------------------------
//  Motor
// ---------------------------------------------------------------------

// Speed percent (1..100) -> steps/second.
float stepsPerSecond() {
  return MOTOR_MIN_SPEED + (MOTOR_MAX_SPEED - MOTOR_MIN_SPEED) * (speedPercent - 1) / 99.0f;
}

// Speed percent (1..100) <-> Alexa brightness (1..255).
uint8_t alexaValueForSpeed() { return (uint8_t)constrain(lroundf(speedPercent * 2.55f), 1L, 255L); }
uint8_t speedPercentForValue(uint8_t v) { return (uint8_t)constrain(lroundf(v / 2.55f), 1L, 100L); }

// Applies a new speed. Safe while moving: AccelStepper adjusts on the fly.
void setSpeedPercent(uint8_t pct) {
  pct = constrain(pct, (uint8_t)1, (uint8_t)100);
  if (pct == speedPercent) return;
  speedPercent = pct;
  stepper.setMaxSpeed(stepsPerSecond());
  if (mode == Mode::Calibrating) {
    stepper.setSpeed(calibrationDir * stepsPerSecond());
  }
  saveSpeed();
  Serial.printf("[motor] speed %u%% = %.0f steps/s\n", speedPercent, stepsPerSecond());
}

// Alexa sees "off" only when the curtain sits fully at the "off" end
// (closed, or open if INVERT_ON_OFF). Anywhere else it is "on".
bool alexaOnForPosition(long pos) {
  long offEnd = INVERT_ON_OFF ? totalSteps : 0;
  return pos != offEnd;
}

// Reports on/off from the curtain position and brightness from the speed.
void syncAlexa() {
  if (!alexaDevice) return;
  alexaDevice->setValue(alexaValueForSpeed());  // also stored as "last" brightness
  if (!alexaOnForPosition(stepper.currentPosition())) alexaDevice->setValue(0);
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
  stepper.setSpeed(calibrationDir * stepsPerSecond());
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

void moveToOnEnd() { if (INVERT_ON_OFF) closeCurtain(); else openCurtain(); }
void moveToOffEnd() { if (INVERT_ON_OFF) openCurtain(); else closeCurtain(); }

// Called by Alexa.
// - "turn on" / "turn off": moves to the matching end at the saved speed.
// - "set curtain to 40%": only changes the speed (also while moving). It never
//   starts a move: Alexa often sends "on" together with the brightness, so the
//   two cannot be told apart, and a speed change moving the curtain would be
//   surprising. Alexa is then told the on/off state it had before.
void onAlexa(EspalexaDevice *d) {
  if (!d) return;
  switch (d->getLastChangedProperty()) {
    case EspalexaDeviceProperty::off:
      Serial.println("[alexa] off");
      moveToOffEnd();
      break;
    case EspalexaDeviceProperty::on:
      Serial.println("[alexa] on");
      setSpeedPercent(speedPercentForValue(d->getLastValue()));
      moveToOnEnd();
      break;
    case EspalexaDeviceProperty::bri:
      Serial.printf("[alexa] brightness %u\n", d->getValue());
      setSpeedPercent(speedPercentForValue(d->getValue()));
      break;
    default:
      break;
  }
  // Report the real state: on/off follows the curtain (or the move just
  // started), brightness follows the speed.
  bool on = mode == Mode::Moving ? alexaOnForPosition(stepper.targetPosition())
                                 : alexaOnForPosition(stepper.currentPosition());
  d->setValue(alexaValueForSpeed());
  if (!on) d->setValue(0);
}

const char *modeName() {
  switch (mode) {
    case Mode::Moving: return "moving";
    case Mode::Calibrating: return "calibrating";
    default: return "idle";
  }
}

void sendStatus() {
  char json[256];
  snprintf(json, sizeof(json),
           "{\"mode\":\"%s\",\"position\":%ld,\"total_steps\":%ld,\"open_pct\":%ld,"
           "\"speed_pct\":%u,\"steps_per_s\":%ld,\"invert_on_off\":%s,"
           "\"discovery_s\":%ld}",
           modeName(), stepper.currentPosition(), totalSteps,
           lroundf(100.0f * stepper.currentPosition() / totalSteps), speedPercent,
           lroundf(stepsPerSecond()), INVERT_ON_OFF ? "true" : "false",
           discoverySecondsLeft());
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
  // /speed?value=40 sets the speed (1-100%), same as the Alexa brightness.
  server.on("/speed", HTTP_GET, [] {
    long v = server.arg("value").toInt();
    if (v < 1 || v > 100) {
      server.send(400, "text/plain", "Use /speed?value=N with N from 1 to 100.\n");
      return;
    }
    setSpeedPercent((uint8_t)v);
    syncAlexa();
    sendStatus();
  });
  // /discover keeps the device fully awake so Alexa can find it.
  // /discover?seconds=600 picks the length (default DISCOVERY_WINDOW_S).
  server.on("/discover", HTTP_GET, [] {
    long s = server.hasArg("seconds") ? server.arg("seconds").toInt() : DISCOVERY_WINDOW_S;
    openDiscoveryWindow((unsigned long)constrain(s, 10L, 3600L));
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

  stepper.setAcceleration(MOTOR_ACCELERATION);
  stepper.disableOutputs();  // coils off while idle (keeps the motor cool)
  loadState();
  stepper.setMaxSpeed(stepsPerSecond());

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
    Serial.printf("[http] %s %s from %s\n", server.method() == HTTP_GET ? "GET" : "PUT/POST",
                  server.uri().c_str(), server.client().remoteIP().toString().c_str());
    if (!espalexa.handleAlexaApiCall(server.uri(), server.arg("plain"))) {
      server.send(404, "text/plain", "Not found");
    }
  });
  alexaDevice = new EspalexaDevice(ALEXA_DEVICE_NAME, onAlexa, EspalexaDeviceType::dimmable,
                                   alexaValueForSpeed());
  espalexa.addDevice(alexaDevice);
  syncAlexa();
  // Also calls server.begin() and joins the SSDP multicast group.
  if (espalexa.begin(&server)) {
    Serial.println("[alexa] ready (Hue emulation on port 80, SSDP on UDP 1900)");
  } else {
    Serial.println("[alexa] FAILED to join SSDP multicast: Alexa cannot discover the device");
  }
  openDiscoveryWindow(DISCOVERY_WINDOW_S);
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
  updateDiscoveryWindow();

  // While stopped, yield so the CPU can idle (or light sleep). Never while the
  // motor runs: it needs run()/runSpeed() called as often as possible. During
  // the discovery window, poll often so no SSDP search waits in the queue.
  if (mode == Mode::Idle) delay(discoveryAwake ? 5 : IDLE_LOOP_DELAY_MS);
}
