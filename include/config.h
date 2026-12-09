#pragma once

// =====================================================================
//  Configuração da cortina. Ajuste aqui e grave o firmware novamente.
// =====================================================================

// Nome do dispositivo como aparece na Alexa ("Alexa, ligar cortina").
#define ALEXA_DEVICE_NAME "Cortina"

// Nome da rede WiFi temporária criada para configurar o WiFi (WiFiManager).
#define CONFIG_AP_NAME "Cortina-Setup"
// Senha dessa rede temporária (mínimo 8 caracteres; "" deixa aberta).
#define CONFIG_AP_PASSWORD "cortina123"

// ---------------------------------------------------------------------
//  Feature toggles
// ---------------------------------------------------------------------

// false: "ligar" ABRE e "desligar" FECHA.
// true : "ligar" FECHA e "desligar" ABRE.
#define INVERT_ON_OFF false

// Sentido físico do motor. Se a cortina andar ao contrário (fechar quando
// deveria abrir), troque para true em vez de mexer nos fios.
#define INVERT_MOTOR_DIRECTION false

// ---------------------------------------------------------------------
//  Motor (28BYJ-48 + ULN2003)
// ---------------------------------------------------------------------

// Pinos do ESP32 ligados a IN1..IN4 do ULN2003.
#define PIN_IN1 26
#define PIN_IN2 25
#define PIN_IN3 33
#define PIN_IN4 32

// Quantidade de passos (meio-passo) entre totalmente aberta e totalmente
// fechada. Usado até a primeira calibração; depois vale o valor salvo.
// Referência: 1 volta do 28BYJ-48 ~= 4096 meio-passos.
#define DEFAULT_TOTAL_STEPS 20000

// Velocidade e aceleração em passos/segundo. O 28BYJ-48 em 5 V costuma
// perder passos acima de ~1000 passos/s em meio-passo.
#define MOTOR_MAX_SPEED 800.0
#define MOTOR_ACCELERATION 400.0

// Limite de segurança da calibração: para sozinho se passar disto.
#define CALIBRATION_MAX_STEPS 400000

// ---------------------------------------------------------------------
//  Botão de calibração e LED
// ---------------------------------------------------------------------

// Botão entre o pino e o GND (usa o pull-up interno).
#define PIN_BUTTON 27
// LED azul da placa: pisca durante a calibração.
#define PIN_LED 2

// Segurar o botão por este tempo (ms) apaga o WiFi salvo e reabre o portal.
#define WIFI_RESET_HOLD_MS 10000
