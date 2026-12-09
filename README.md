# Cortina automatizada com Alexa

Firmware para ESP32 (DevKit de 30 pinos) que abre e fecha uma cortina com um
motor de passo 28BYJ-48 e driver ULN2003, controlado pela Alexa.

- **"Alexa, ligar cortina"** abre; **"Alexa, desligar cortina"** fecha.
- **"Alexa, definir cortina para 50%"** deixa meio aberta.
- Um feature toggle (`INVERT_ON_OFF`) inverte ligar/desligar.
- O curso (quantidade de passos) é calibrado com um botão e fica salvo na
  memória do ESP32, junto com a posição atual. Sobrevive a quedas de energia.

## Como a Alexa enxerga o dispositivo

Usamos a biblioteca [Espalexa](https://github.com/Aircoookie/Espalexa), que
faz o ESP32 se passar por uma lâmpada Philips Hue na rede local. Não precisa
de conta, nuvem nem skill: basta o Echo estar na mesma rede WiFi.

Por ser uma "lâmpada dimerizável", além de ligar/desligar dá para usar a
porcentagem como abertura parcial. No app Alexa você pode trocar o tipo do
dispositivo para "Tomada" ou "Interruptor" se preferir o ícone, e também criar
rotinas como "Alexa, abrir cortina" → ligar Cortina.

## Ligações

| ESP32 | Destino |
|-------|---------|
| GPIO 26 | ULN2003 IN1 |
| GPIO 25 | ULN2003 IN2 |
| GPIO 33 | ULN2003 IN3 |
| GPIO 32 | ULN2003 IN4 |
| VIN (5 V) | ULN2003 + |
| GND | ULN2003 − |
| GPIO 27 | Botão de calibração (outro lado do botão no GND) |
| GPIO 2 | LED azul da placa (pisca durante a calibração) |

Os pinos ficam em `include/config.h`. Se a fonte USB não aguentar o motor,
alimente o ULN2003 com uma fonte de 5 V separada e una os GNDs.

## Configuração

Tudo fica em [`include/config.h`](include/config.h):

| Opção | Padrão | O que faz |
|-------|--------|-----------|
| `ALEXA_DEVICE_NAME` | `"Cortina"` | Nome falado para a Alexa |
| `INVERT_ON_OFF` | `false` | `true` faz "ligar" fechar e "desligar" abrir |
| `INVERT_MOTOR_DIRECTION` | `false` | Troca o sentido de giro, se a cortina andar ao contrário |
| `DEFAULT_TOTAL_STEPS` | `20000` | Curso usado até a primeira calibração |
| `MOTOR_MAX_SPEED` / `MOTOR_ACCELERATION` | `800` / `400` | Velocidade em meio-passos/s |
| `CONFIG_AP_NAME` / `CONFIG_AP_PASSWORD` | `Cortina-Setup` / `cortina123` | Rede para configurar o WiFi |

## Gravando

Com o [PlatformIO](https://platformio.org/) instalado (extensão do VS Code ou CLI):

```sh
pio run -t upload
pio device monitor
```

A cada push o GitHub Actions compila o firmware e deixa o `firmware.bin`
disponível como artefato.

## Primeiro uso

1. **WiFi:** na primeira vez o ESP32 cria a rede `Cortina-Setup` (senha
   `cortina123`). Conecte pelo celular, escolha sua rede e digite a senha.
2. **Alexa:** diga "Alexa, descobrir dispositivos" (ou use o app). Deve
   aparecer "Cortina".
3. **Calibração:** veja abaixo.

## Calibração com o botão

1. Deixe a cortina totalmente **fechada** (ou totalmente aberta).
2. Toque no botão. O LED pisca e o motor anda para o lado oposto ao último
   estado salvo (se estava mais para fechada, abre; se mais para aberta, fecha).
3. Quando a cortina chegar ao fim, toque no botão de novo. Os passos
   contados viram o novo curso e a posição é salva.

Outros usos do botão:

- Tocar com o motor andando para a cortina onde ela estiver.
- Segurar por 10 segundos apaga o WiFi salvo e reabre a rede `Cortina-Setup`.

Na primeira vez a posição salva é "fechada", então a calibração vai abrir.

## Ajustando pelo navegador

O ESP32 responde em `http://<ip-do-esp32>/` (o IP aparece no monitor serial):

| Endereço | O que faz |
|----------|-----------|
| `/status` | Estado atual em JSON |
| `/abrir`, `/fechar`, `/parar` | Comandos manuais |
| `/passos?valor=12345` | Define o curso sem calibrar |
| `/passos?valor=12345&posicao=fechada` | Define o curso e diz onde a cortina está agora (`aberta` ou `fechada`) |

## Limitações conhecidas

- O 28BYJ-48 não tem sensor de fim de curso: se a energia cair com o motor
  andando, a posição salva é a do início do movimento. Nesse caso recalibre.
- A Alexa precisa estar na mesma rede local que o ESP32.
