#pragma once

// =====================================================================
//  Curtain configuration. Change values here and flash the firmware again.
// =====================================================================

// Device name as Alexa hears it ("Alexa, turn on <name>").
// Use a word that matches your Alexa language.
#define ALEXA_DEVICE_NAME "Cortina"

// Temporary WiFi network created to set up WiFi (WiFiManager).
#define CONFIG_AP_NAME "Curtain-Setup"
// Password for that network (at least 8 characters; "" leaves it open).
#define CONFIG_AP_PASSWORD "curtain123"

// ---------------------------------------------------------------------
//  Feature toggles
// ---------------------------------------------------------------------

// false: "turn on" OPENS and "turn off" CLOSES.
// true : "turn on" CLOSES and "turn off" OPENS.
#define INVERT_ON_OFF false

// Physical motor direction. If the curtain moves the wrong way (closes
// when it should open), set this to true instead of rewiring.
#define INVERT_MOTOR_DIRECTION false

// ---------------------------------------------------------------------
//  Motor (28BYJ-48 + ULN2003)
// ---------------------------------------------------------------------

// ESP32 pins wired to IN1..IN4 on the ULN2003.
#define PIN_IN1 26
#define PIN_IN2 25
#define PIN_IN3 33
#define PIN_IN4 32

// Number of half-steps between fully open and fully closed. Used until
// the first calibration; after that the saved value wins.
// Reference: one 28BYJ-48 revolution is about 4096 half-steps.
#define DEFAULT_TOTAL_STEPS 20000

// Speed range in half-steps/second. The Alexa brightness (1-100%) picks a
// speed inside this range: 1% = MOTOR_MIN_SPEED, 100% = MOTOR_MAX_SPEED.
// A 28BYJ-48 at 5 V tends to skip steps above ~1000 half-steps/s, and gets
// weak (less torque) as it approaches that limit.
#define MOTOR_MIN_SPEED 150.0
#define MOTOR_MAX_SPEED 800.0
// Speed used until the first time Alexa sets a brightness (1-100%).
#define DEFAULT_SPEED_PERCENT 100
// Acceleration in half-steps/second^2.
#define MOTOR_ACCELERATION 400.0

// Calibration safety limit: stops by itself past this many steps.
#define CALIBRATION_MAX_STEPS 400000

// ---------------------------------------------------------------------
//  Calibration button and LED
// ---------------------------------------------------------------------

// Button between this pin and GND (uses the internal pull-up).
#define PIN_BUTTON 27
// On-board blue LED: blinks during calibration.
#define PIN_LED 2

// Holding the button this long (ms) erases saved WiFi and reopens the portal.
#define WIFI_RESET_HOLD_MS 10000

// ---------------------------------------------------------------------
//  Power saving (battery operation)
// ---------------------------------------------------------------------

// CPU clock in MHz while working. 80 is the lowest that keeps WiFi working.
#define CPU_FREQ_MHZ 80

// WiFi power save mode:
//   WIFI_PS_NONE      - radio always on (fastest, highest draw)
//   WIFI_PS_MIN_MODEM - radio sleeps between router beacons (default)
//   WIFI_PS_MAX_MODEM - sleeps longer; lowest draw, but Alexa discovery and
//                       commands may get slow or flaky
#define WIFI_POWER_SAVE WIFI_PS_MIN_MODEM

// Automatic light sleep: while the motor is stopped the CPU sleeps between
// WiFi beacons and wakes for button checks and network traffic. Cuts the
// average draw a lot, but Alexa commands may take a moment longer and
// discovery can need a retry. Needs the custom SDK build in platformio.ini.
#define ENABLE_LIGHT_SLEEP true

// Lowest CPU clock (MHz) used by automatic frequency scaling. 40 = crystal.
#define CPU_MIN_FREQ_MHZ 40

// Alexa discovery window (seconds). For this long after boot (and after
// opening /discover in a browser) the radio and CPU stay fully awake, so the
// multicast discovery packets from the Echo are not missed. Say
// "Alexa, discover devices" during this window. 0 disables it.
#define DISCOVERY_WINDOW_S 300

// Print Alexa discovery traffic (SSDP searches and API calls) on the serial
// monitor at 115200 baud. Useful while setting up; set to false afterwards.
#define ALEXA_DEBUG_LOG true

// How long loop() sleeps between checks (ms) when the motor is stopped.
// This is also how often the button is polled. Longer means deeper savings
// with light sleep, but a slower response to the button.
#define IDLE_LOOP_DELAY_MS 100
