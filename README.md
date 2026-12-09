# Alexa-controlled curtain

Firmware for an ESP32 (30-pin DevKit) that opens and closes a curtain with a
28BYJ-48 stepper motor and ULN2003 driver, controlled by Alexa.

- **"Alexa, turn on curtain"** opens it; **"Alexa, turn off curtain"** closes it.
- **"Alexa, set curtain to 50%"** opens it halfway.
- A feature toggle (`INVERT_ON_OFF`) swaps on and off.
- The travel (number of steps) is calibrated with a button and saved in the
  ESP32's flash, together with the current position, so it survives power loss.

## How Alexa sees the device

The firmware uses [Espalexa](https://github.com/Aircoookie/Espalexa), which
makes the ESP32 pose as a Philips Hue bulb on the local network. No account,
cloud or skill is needed: the Echo only has to be on the same WiFi network.

Because it is a dimmable "light", the percentage works as a partial opening on
top of on/off. In the Alexa app you can change the device type to "Plug" or
"Switch" if you prefer that icon, and create routines such as
"Alexa, open the curtain" → turn on Curtain.

## Wiring

| ESP32 | To |
|-------|----|
| GPIO 26 | ULN2003 IN1 |
| GPIO 25 | ULN2003 IN2 |
| GPIO 33 | ULN2003 IN3 |
| GPIO 32 | ULN2003 IN4 |
| VIN (5 V) | ULN2003 + |
| GND | ULN2003 − |
| GPIO 27 | Calibration button (other side of the button to GND) |
| GPIO 2 | On-board blue LED (blinks during calibration) |

Pins are set in `include/config.h`. If USB power can't drive the motor, power
the ULN2003 from a separate 5 V supply and join the grounds.

## Configuration

Everything lives in [`include/config.h`](include/config.h):

| Option | Default | What it does |
|--------|---------|--------------|
| `ALEXA_DEVICE_NAME` | `"Cortina"` | Name you say to Alexa |
| `INVERT_ON_OFF` | `false` | `true` makes "on" close and "off" open |
| `INVERT_MOTOR_DIRECTION` | `false` | Reverses rotation if the curtain moves the wrong way |
| `DEFAULT_TOTAL_STEPS` | `20000` | Travel used until the first calibration |
| `MOTOR_MAX_SPEED` / `MOTOR_ACCELERATION` | `800` / `400` | Speed in half-steps/s |
| `CONFIG_AP_NAME` / `CONFIG_AP_PASSWORD` | `Curtain-Setup` / `curtain123` | Network used to set up WiFi |
| `CPU_FREQ_MHZ` | `80` | CPU clock; 80 MHz is the lowest that keeps WiFi working |
| `WIFI_POWER_SAVE` | `WIFI_PS_MIN_MODEM` | WiFi modem sleep mode (see Power consumption) |
| `IDLE_LOOP_DELAY_MS` | `10` | How long the main loop idles between checks while stopped |

## Flashing

With [PlatformIO](https://platformio.org/) installed (VS Code extension or CLI):

```sh
pio run -t upload
pio device monitor
```

On every push, GitHub Actions builds the firmware and uploads `firmware.bin`
as a build artifact.

## First use

1. **WiFi:** on first boot the ESP32 creates the `Curtain-Setup` network
   (password `curtain123`). Connect from your phone, pick your network and
   enter its password.
2. **Alexa:** say "Alexa, discover devices" (or use the app). The curtain
   should show up under the name from `ALEXA_DEVICE_NAME`.
3. **Calibration:** see below.

## Calibrating with the button

1. Put the curtain fully **closed** (or fully open).
2. Press the button. The LED blinks and the motor runs toward the side
   opposite the last saved state (if it was mostly closed, it opens; if mostly
   open, it closes).
3. When the curtain reaches the end, press the button again. The counted
   steps become the new travel and the position is saved.

Other button uses:

- Pressing while the motor runs stops the curtain where it is.
- Holding for 10 seconds erases saved WiFi and reopens `Curtain-Setup`.

On first boot the saved position is "closed", so calibration will open.

## Browser controls

The ESP32 answers at `http://<esp32-ip>/` (the IP is printed on the serial monitor):

| Path | What it does |
|------|--------------|
| `/status` | Current state as JSON |
| `/open`, `/close`, `/stop` | Manual commands |
| `/steps?value=12345` | Sets the travel without calibrating |
| `/steps?value=12345&position=closed` | Sets the travel and where the curtain is now (`open` or `closed`) |

## Power consumption

The firmware is tuned for battery use:

- Motor coils are switched off whenever the motor is stopped.
- Bluetooth is shut down and its memory released.
- The CPU runs at 80 MHz instead of 240 MHz.
- WiFi uses modem sleep: the radio sleeps between router beacons.
- The main loop idles while the motor is stopped, and the LED stays off.

Even so, Alexa needs the ESP32 connected to WiFi at all times, so expect an
average of roughly 20–40 mA (more on a DevKit board, whose power LED, USB-serial
chip and voltage regulator draw a few mA on their own). That is days, not months,
on typical batteries. Each open or close costs little in comparison: the motor
draws about 240 mA for the length of the move.

`WIFI_PS_MAX_MODEM` saves a bit more but may make Alexa discovery and commands
slow or unreliable; test it before relying on it.

## Known limitations

- The 28BYJ-48 has no end-stop sensor: if power drops while the motor is
  running, the saved position is where the move started. Recalibrate then.
- Alexa must be on the same local network as the ESP32.
