// Automated curtain: ESP32 + 28BYJ-48/ULN2003, controlled by Alexa through
// Sinric Pro (cloud skill, so no local discovery is needed).
//
// Internal convention: position 0 = fully CLOSED,
//                      position totalSteps = fully OPEN.

#include "config.h"

#if SINRIC_DEBUG_LOG
#define ENABLE_DEBUG  // Sinric Pro library logs to the serial port
#define DEBUG_ESP_PORT Serial
#define NODEBUG_WEBSOCKETS
#define NDEBUG
#endif

#include <Arduino.h>
#include <AccelStepper.h>
#include <Preferences.h>
#include <SinricPro.h>
#include <SinricProBlinds.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_bt.h>
#include <esp_pm.h>
#include <esp_system.h>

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

// Sinric Pro credentials, typed in the WiFi setup portal and kept in NVS.
String sinricAppKey, sinricAppSecret, sinricDeviceId;
bool sinricReady = false;

Mode mode = Mode::Idle;
long totalSteps = DEFAULT_TOTAL_STEPS;
int calibrationDir = 1;  // +1 = opening, -1 = closing
uint8_t speedPercent = DEFAULT_SPEED_PERCENT;  // 1..100, set with /speed

// ---------------------------------------------------------------------
//  Power management
// ---------------------------------------------------------------------
// With automatic light sleep the chip sleeps whenever every task is idle.
// The motor needs steady step timing, so a lock blocks light sleep (and
// frequency scaling) for as long as it runs.

esp_pm_lock_handle_t motorPmLock = nullptr;     // no light sleep while moving
esp_pm_lock_handle_t motorCpuLock = nullptr;    // full CPU clock while moving
bool motorPmLockHeld = false;
esp_pm_lock_handle_t netSleepLock = nullptr;    // no light sleep while reconnecting
esp_pm_lock_handle_t netCpuLock = nullptr;      // full CPU clock while reconnecting
bool netLockHeld = false;

void setupPowerManagement() {
#if ENABLE_LIGHT_SLEEP
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = CPU_FREQ_MHZ;
  pm.min_freq_mhz = CPU_MIN_FREQ_MHZ;
  pm.light_sleep_enable = true;
  esp_err_t err = esp_pm_configure(&pm);
  if (err == ESP_OK) {
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "motor", &motorPmLock);
    // Without this, frequency scaling may drop the CPU to 40 MHz mid-move and
    // the step timing turns irregular (the motor vibrates instead of turning).
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "motor_cpu", &motorCpuLock);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "net", &netSleepLock);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "net_cpu", &netCpuLock);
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
  if (needAwake) {
    esp_pm_lock_acquire(motorPmLock);
    if (motorCpuLock) esp_pm_lock_acquire(motorCpuLock);
  } else {
    if (motorCpuLock) esp_pm_lock_release(motorCpuLock);
    esp_pm_lock_release(motorPmLock);
  }
  motorPmLockHeld = needAwake;
}

// Keeps the chip fully awake (no light sleep, full clock, radio on) while
// the Sinric Pro connection is down: a TLS handshake at 40 MHz with the CPU
// dozing between beacons can time out and fail again and again.
void setNetworkAwake(bool awake) {
  if (awake == netLockHeld) return;
  netLockHeld = awake;
  if (awake) {
    if (netSleepLock) esp_pm_lock_acquire(netSleepLock);
    if (netCpuLock) esp_pm_lock_acquire(netCpuLock);
    WiFi.setSleep(WIFI_PS_NONE);
  } else {
    WiFi.setSleep(WIFI_POWER_SAVE);
    if (netCpuLock) esp_pm_lock_release(netCpuLock);
    if (netSleepLock) esp_pm_lock_release(netSleepLock);
  }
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
  sinricAppKey = prefs.getString("sp_key", "");
  sinricAppSecret = prefs.getString("sp_secret", "");
  sinricDeviceId = prefs.getString("sp_device", "");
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

// Position <-> percent open (0 = closed, 100 = open).
int openPercent(long pos) { return (int)constrain(lroundf(100.0f * pos / totalSteps), 0L, 100L); }
long stepsForPercent(int pct) { return lroundf(totalSteps * constrain(pct, 0, 100) / 100.0f); }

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

// Alexa shows the curtain as "off" only while it sits fully at the "off" end
// (closed, or open if INVERT_ON_OFF). Anywhere else it is "on".
bool alexaOnForPosition(long pos) {
  long offEnd = INVERT_ON_OFF ? totalSteps : 0;
  return pos != offEnd;
}

// Reports the real position and on/off state to Sinric Pro (and Alexa).
// Called only when the motor stops, which stays well inside the event limits.
void syncAlexa() {
  if (!sinricReady || !SinricPro.isConnected()) {
    if (sinricReady) Serial.println("[sinric] offline, state not reported");
    return;
  }
  SinricProBlinds &blinds = SinricPro[sinricDeviceId];
  long pos = stepper.currentPosition();
  bool okRange = blinds.sendRangeValueEvent(openPercent(pos));
  bool okPower = blinds.sendPowerStateEvent(alexaOnForPosition(pos));
  Serial.printf("[sinric] reported %d%% open, %s (%s)\n", openPercent(pos),
                alexaOnForPosition(pos) ? "on" : "off",
                okRange && okPower ? "sent" : "event refused, rate limit?");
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

// "Alexa, open/close the curtain" or "turn on/off": moves to that end.
// Every Alexa request must be answered within a few seconds, so the
// callbacks only start the move and return at once.
bool rejectWhileCalibrating() {
  if (mode != Mode::Calibrating) return false;
  Serial.println("[alexa] rejected: calibration in progress");
  SinricPro.setResponseMessage("Calibration in progress");
  return true;
}

bool onPowerState(const String &, bool &state) {
  Serial.printf("[alexa] %lu ms: power %s\n", millis(), state ? "on" : "off");
  if (rejectWhileCalibrating()) return false;
  if (state) moveToOnEnd();
  else moveToOffEnd();
  return true;
}

// "Alexa, set the curtain to 40%": 0 = closed, 100 = open.
bool onRangeValue(const String &, int &position) {
  position = constrain(position, 0, 100);
  Serial.printf("[alexa] %lu ms: position %d%%\n", millis(), position);
  if (rejectWhileCalibrating()) return false;
  moveTo(stepsForPercent(position));
  return true;
}

// "Alexa, open the curtain a bit more": relative change in percent.
bool onAdjustRangeValue(const String &, int &delta) {
  long from = mode == Mode::Moving ? stepper.targetPosition() : stepper.currentPosition();
  int position = constrain(openPercent(from) + delta, 0, 100);
  Serial.printf("[alexa] %lu ms: adjust %+d%% -> %d%%\n", millis(), delta, position);
  if (rejectWhileCalibrating()) return false;
  moveTo(stepsForPercent(position));
  delta = position;  // Sinric expects the new absolute value back
  return true;
}

void setupSinricPro() {
  if (sinricAppKey.isEmpty() || sinricAppSecret.isEmpty() || sinricDeviceId.isEmpty()) {
    Serial.println("[sinric] no credentials: hold the button 10 s and fill them in the portal");
    return;
  }
  SinricProBlinds &blinds = SinricPro[sinricDeviceId];
  blinds.onPowerState(onPowerState);
  blinds.onRangeValue(onRangeValue);
  blinds.onAdjustRangeValue(onAdjustRangeValue);
  SinricPro.onConnected([] {
    Serial.println("[sinric] connected");
    syncAlexa();
  });
  SinricPro.onDisconnected([] {
    Serial.printf("[sinric] disconnected (WiFi %s)\n",
                  WiFi.status() == WL_CONNECTED ? "still connected" : "down");
  });
  SinricPro.restoreDeviceStates(false);  // never move the curtain on boot
  SinricPro.begin(sinricAppKey, sinricAppSecret);
  sinricReady = true;
}

// Why the chip last restarted. "brownout" means the supply voltage dropped,
// usually because the motor pulls too much current from the same source.
const char *resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash (panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout (low voltage)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_EXT: return "reset pin";
    default: return "other";
  }
}

const char *modeName() {
  switch (mode) {
    case Mode::Moving: return "moving";
    case Mode::Calibrating: return "calibrating";
    default: return "idle";
  }
}

void sendStatus() {
  char json[384];
  snprintf(json, sizeof(json),
           "{\"mode\":\"%s\",\"position\":%ld,\"total_steps\":%ld,\"open_pct\":%ld,"
           "\"speed_pct\":%u,\"steps_per_s\":%ld,\"invert_on_off\":%s,"
           "\"sinric\":\"%s\",\"wifi_rssi\":%d,\"uptime_s\":%lu,\"free_heap\":%u,"
           "\"reset_reason\":\"%s\"}",
           modeName(), stepper.currentPosition(), totalSteps,
           lroundf(100.0f * stepper.currentPosition() / totalSteps), speedPercent,
           lroundf(stepsPerSecond()), INVERT_ON_OFF ? "true" : "false",
           !sinricReady ? "not configured" : SinricPro.isConnected() ? "connected" : "offline",
           (int)WiFi.RSSI(), millis() / 1000, (unsigned)ESP.getFreeHeap(), resetReasonName());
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
  // /speed?value=40 sets the speed (1-100%).
  server.on("/speed", HTTP_GET, [] {
    long v = server.arg("value").toInt();
    if (v < 1 || v > 100) {
      server.send(400, "text/plain", "Use /speed?value=N with N from 1 to 100.\n");
      return;
    }
    setSpeedPercent((uint8_t)v);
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
  Serial.printf("\n[boot] reset reason: %s\n", resetReasonName());
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  stepper.setAcceleration(MOTOR_ACCELERATION);
  stepper.disableOutputs();  // coils off while idle (keeps the motor cool)
  loadState();
  stepper.setMaxSpeed(stepsPerSecond());

  // WiFi setup portal. It also asks for the Sinric Pro credentials, and opens
  // by itself when they are missing even if WiFi is already saved.
  WiFiManager wm;
  wm.setConfigPortalTimeout(300);
  WiFiManagerParameter keyParam("sp_key", "Sinric Pro App Key", sinricAppKey.c_str(), 40);
  WiFiManagerParameter secretParam("sp_secret", "Sinric Pro App Secret",
                                   sinricAppSecret.c_str(), 80);
  WiFiManagerParameter deviceParam("sp_device", "Sinric Pro Device ID (Blinds)",
                                   sinricDeviceId.c_str(), 30);
  wm.addParameter(&keyParam);
  wm.addParameter(&secretParam);
  wm.addParameter(&deviceParam);
  WiFi.setHostname("curtain");
  bool haveSinric = !sinricAppKey.isEmpty() && !sinricAppSecret.isEmpty() &&
                    !sinricDeviceId.isEmpty();
  if (!haveSinric) Serial.println("[wifi] Sinric Pro credentials missing, opening the portal");
  bool connected = haveSinric ? wm.autoConnect(CONFIG_AP_NAME, CONFIG_AP_PASSWORD)
                              : wm.startConfigPortal(CONFIG_AP_NAME, CONFIG_AP_PASSWORD);
  // Portal closed without credentials: still join the saved WiFi so the
  // browser controls keep working.
  if (!connected) connected = wm.autoConnect(CONFIG_AP_NAME, CONFIG_AP_PASSWORD);
  // Keep whatever was typed in the portal (fields are prefilled, so unchanged
  // values are simply written again).
  String key = String(keyParam.getValue()), secret = String(secretParam.getValue()),
         device = String(deviceParam.getValue());
  key.trim(); secret.trim(); device.trim();
  if (key != sinricAppKey || secret != sinricAppSecret || device != sinricDeviceId) {
    sinricAppKey = key; sinricAppSecret = secret; sinricDeviceId = device;
    prefs.putString("sp_key", key);
    prefs.putString("sp_secret", secret);
    prefs.putString("sp_device", device);
    Serial.println("[sinric] credentials saved");
  }
  if (!connected && WiFi.status() != WL_CONNECTED) {
    Serial.println("[wifi] not connected, restarting");
    ESP.restart();
  }
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
    Serial.printf("[wifi] disconnected, reason %u\n", info.wifi_sta_disconnected.reason);
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) { Serial.println("[wifi] got IP again"); },
               ARDUINO_EVENT_WIFI_STA_GOT_IP);
  WiFi.setSleep(WIFI_POWER_SAVE);  // modem sleep between beacons (light sleep needs it)
  setupPowerManagement();
  Serial.printf("[wifi] connected, IP %s\n", WiFi.localIP().toString().c_str());

  setupHttp();
  server.begin();
  setupSinricPro();
}

// Connection watchdog. While Sinric Pro is offline the chip stays fully
// awake; if WiFi is down for too long it reconnects WiFi, and if Sinric Pro
// stays offline for too long (and the motor is stopped) it restarts. The
// position is saved in flash, so a restart is harmless.
unsigned long offlineSince = 0;
bool wifiKicked = false;

void checkConnection() {
  if (!sinricReady) return;
  if (SinricPro.isConnected()) {
    if (offlineSince) {
      Serial.printf("[net] back online after %lu s\n", (millis() - offlineSince) / 1000);
      offlineSince = 0;
      wifiKicked = false;
      setNetworkAwake(false);
    }
    return;
  }
  unsigned long now = millis();
  if (!offlineSince) {
    offlineSince = now ? now : 1;
    setNetworkAwake(true);
    Serial.println("[net] Sinric Pro offline, staying awake until it reconnects");
  }
  unsigned long offlineMs = now - offlineSince;
  if (!wifiKicked && offlineMs > WIFI_KICK_AFTER_MS && WiFi.status() != WL_CONNECTED) {
    wifiKicked = true;
    Serial.println("[net] WiFi still down, reconnecting");
    WiFi.reconnect();
  }
  if (offlineMs > OFFLINE_RESTART_AFTER_MS && mode == Mode::Idle) {
    Serial.println("[net] offline for too long, restarting");
    savePosition();
    delay(200);
    ESP.restart();
  }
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
  // Network work (TLS to Sinric Pro, HTTP) can take milliseconds per call.
  // While the motor runs, do it only every NETWORK_POLL_WHILE_MOVING_MS so
  // the steps keep a steady rhythm.
  static unsigned long lastNetwork = 0;
  if (mode == Mode::Idle || millis() - lastNetwork >= NETWORK_POLL_WHILE_MOVING_MS) {
    lastNetwork = millis();
    server.handleClient();
    if (sinricReady) SinricPro.handle();
  }
  checkConnection();

  // While stopped, yield so the CPU can idle (or light sleep). Never while the
  // motor runs: it needs run()/runSpeed() called as often as possible.
  if (mode == Mode::Idle) delay(IDLE_LOOP_DELAY_MS);
}
