// Cortina automatizada: ESP32 + 28BYJ-48/ULN2003, controlada pela Alexa.
//
// Convenção interna: posição 0 = totalmente FECHADA,
//                    posição totalSteps = totalmente ABERTA.

#include <Arduino.h>
#include <AccelStepper.h>
#include <Espalexa.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiManager.h>

#include "config.h"

// ---------------------------------------------------------------------
//  Estado
// ---------------------------------------------------------------------

enum class Mode { Idle, Moving, Calibrating };

// A ordem IN1-IN3-IN2-IN4 é a sequência correta do 28BYJ-48 no
// AccelStepper. Inverter a ordem dos pinos inverte o sentido de giro.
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
int calibrationDir = 1;  // +1 = abrindo, -1 = fechando

// ---------------------------------------------------------------------
//  Persistência (NVS)
// ---------------------------------------------------------------------

void saveTotalSteps() { prefs.putLong("total", totalSteps); }
void savePosition() { prefs.putLong("pos", stepper.currentPosition()); }

void loadState() {
  prefs.begin("cortina", false);
  totalSteps = prefs.getLong("total", DEFAULT_TOTAL_STEPS);
  if (totalSteps <= 0) totalSteps = DEFAULT_TOTAL_STEPS;
  long pos = constrain((long)prefs.getLong("pos", 0), 0L, totalSteps);
  stepper.setCurrentPosition(pos);
  Serial.printf("[estado] passos totais=%ld posicao=%ld\n", totalSteps, pos);
}

// ---------------------------------------------------------------------
//  Motor
// ---------------------------------------------------------------------

// Fração aberta (0.0 = fechada, 1.0 = aberta) <-> valor da Alexa (0..255).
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
    Serial.println("[motor] ignorado: calibracao em andamento");
    return;
  }
  target = constrain(target, 0L, totalSteps);
  if (target == stepper.currentPosition()) return;
  Serial.printf("[motor] indo de %ld para %ld\n", stepper.currentPosition(), target);
  stepper.enableOutputs();
  stepper.moveTo(target);
  mode = Mode::Moving;
}

void openCurtain() { moveTo(totalSteps); }
void closeCurtain() { moveTo(0); }

// Para o motor onde estiver e salva a posição.
void stopMotor() {
  stepper.setCurrentPosition(stepper.currentPosition());  // zera velocidade/alvo
  stepper.disableOutputs();
  mode = Mode::Idle;
  savePosition();
  syncAlexa();
  Serial.printf("[motor] parado em %ld\n", stepper.currentPosition());
}

// ---------------------------------------------------------------------
//  Calibração
// ---------------------------------------------------------------------
// 1º toque no botão: o motor anda até o lado oposto ao estado atual
//    (se está mais para aberta, fecha; se está mais para fechada, abre).
// 2º toque: para, e os passos contados viram o novo curso total.

long calibrationStart = 0;

void startCalibration() {
  calibrationDir = (stepper.currentPosition() * 2 >= totalSteps) ? -1 : 1;
  calibrationStart = stepper.currentPosition();
  stepper.enableOutputs();
  stepper.setSpeed(calibrationDir * MOTOR_MAX_SPEED);
  mode = Mode::Calibrating;
  Serial.printf("[calibracao] iniciada, %s. Toque o botao de novo no fim do curso.\n",
                calibrationDir > 0 ? "abrindo" : "fechando");
}

void finishCalibration() {
  long counted = labs(stepper.currentPosition() - calibrationStart);
  stepper.disableOutputs();
  mode = Mode::Idle;
  digitalWrite(PIN_LED, LOW);

  if (counted < 100) {
    Serial.printf("[calibracao] cancelada: so %ld passos\n", counted);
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
  Serial.printf("[calibracao] concluida: %ld passos, cortina %s\n", totalSteps,
                calibrationDir > 0 ? "aberta" : "fechada");
}

// ---------------------------------------------------------------------
//  Botão
// ---------------------------------------------------------------------
// - Toque curto parado: inicia a calibração.
// - Qualquer toque com o motor andando: para (e encerra a calibração).
// - Segurar por WIFI_RESET_HOLD_MS: apaga o WiFi e reinicia no portal.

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
    Serial.println("[wifi] apagando credenciais e reiniciando");
    WiFiManager wm;
    wm.resetSettings();
    delay(500);
    ESP.restart();
  }
}

// ---------------------------------------------------------------------
//  Alexa e HTTP
// ---------------------------------------------------------------------

// Chamado pela Alexa: "ligar", "desligar" ou "definir cortina para 50%".
void onAlexa(EspalexaDevice *d) {
  if (!d) return;
  float onFraction = d->getValue() / 255.0f;  // 0 quando desligado
  float openFraction = INVERT_ON_OFF ? 1.0f - onFraction : onFraction;
  Serial.printf("[alexa] valor=%u -> %.0f%% aberta\n", d->getValue(), openFraction * 100);
  moveTo(lroundf(openFraction * totalSteps));
}

const char *modeName() {
  switch (mode) {
    case Mode::Moving: return "movendo";
    case Mode::Calibrating: return "calibrando";
    default: return "parada";
  }
}

void sendStatus() {
  char json[200];
  snprintf(json, sizeof(json),
           "{\"modo\":\"%s\",\"posicao\":%ld,\"passos_totais\":%ld,\"aberta_pct\":%ld,"
           "\"inverter_liga_desliga\":%s}",
           modeName(), stepper.currentPosition(), totalSteps,
           lroundf(100.0f * stepper.currentPosition() / totalSteps),
           INVERT_ON_OFF ? "true" : "false");
  server.send(200, "application/json", json);
}

void setupHttp() {
  server.on("/status", HTTP_GET, sendStatus);
  server.on("/abrir", HTTP_GET, [] { openCurtain(); sendStatus(); });
  server.on("/fechar", HTTP_GET, [] { closeCurtain(); sendStatus(); });
  server.on("/parar", HTTP_GET, [] {
    if (mode == Mode::Calibrating) finishCalibration();
    else if (mode == Mode::Moving) stopMotor();
    sendStatus();
  });
  // /passos?valor=12345 define o curso total sem calibrar.
  // Acrescente &posicao=aberta ou &posicao=fechada para dizer onde a cortina está agora.
  server.on("/passos", HTTP_GET, [] {
    long v = server.arg("valor").toInt();
    if (mode != Mode::Idle || v < 100) {
      server.send(400, "text/plain", "Use /passos?valor=N com N >= 100 e a cortina parada.\n");
      return;
    }
    totalSteps = v;
    String where = server.arg("posicao");
    long pos = where == "aberta" ? totalSteps
             : where == "fechada" ? 0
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
  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);

  stepper.setMaxSpeed(MOTOR_MAX_SPEED);
  stepper.setAcceleration(MOTOR_ACCELERATION);
  stepper.disableOutputs();  // bobinas desligadas quando parado (não esquenta)
  loadState();

  WiFiManager wm;
  wm.setConfigPortalTimeout(300);
  WiFi.setHostname("cortina");
  if (!wm.autoConnect(CONFIG_AP_NAME, CONFIG_AP_PASSWORD)) {
    Serial.println("[wifi] sem conexao, reiniciando");
    ESP.restart();
  }
  WiFi.setSleep(false);  // resposta mais rápida à Alexa
  Serial.printf("[wifi] conectado, IP %s\n", WiFi.localIP().toString().c_str());

  setupHttp();
  // Rotas que não são nossas vão para a API da Alexa (como no exemplo
  // EspalexaWithWebServer da biblioteca).
  server.onNotFound([] {
    if (!espalexa.handleAlexaApiCall(server.uri(), server.arg(0))) {
      server.send(404, "text/plain", "Nao encontrado");
    }
  });
  alexaDevice = new EspalexaDevice(ALEXA_DEVICE_NAME, onAlexa, EspalexaDeviceType::dimmable,
                                   alexaValueForPosition(stepper.currentPosition()));
  espalexa.addDevice(alexaDevice);
  espalexa.begin(&server);  // também chama server.begin()
}

unsigned long lastBlink = 0;

void loop() {
  switch (mode) {
    case Mode::Moving:
      if (!stepper.run()) {  // chegou ao alvo
        stepper.disableOutputs();
        mode = Mode::Idle;
        savePosition();
        syncAlexa();
        Serial.printf("[motor] chegou em %ld\n", stepper.currentPosition());
      }
      break;
    case Mode::Calibrating:
      stepper.runSpeed();
      if (millis() - lastBlink > 250) {
        lastBlink = millis();
        digitalWrite(PIN_LED, !digitalRead(PIN_LED));
      }
      if (labs(stepper.currentPosition() - calibrationStart) >= CALIBRATION_MAX_STEPS) {
        Serial.println("[calibracao] limite de seguranca atingido");
        finishCalibration();
      }
      break;
    case Mode::Idle:
      break;
  }

  handleButton();
  espalexa.loop();
}
