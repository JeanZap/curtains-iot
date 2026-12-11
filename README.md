# Alexa-controlled curtain

Firmware for an ESP32 (30-pin DevKit) that opens and closes a curtain with a
28BYJ-48 stepper motor and ULN2003 driver, controlled by Alexa.

- **"Alexa, open the curtain"** / **"Alexa, close the curtain"** (or turn
  on / turn off) moves it to that end.
- **"Alexa, set the curtain to 30%"** moves it to 30% open (0% = closed,
  100% = open).
- A feature toggle (`INVERT_ON_OFF`) swaps on and off.
- The travel (number of steps) is calibrated with a button and saved in the
  ESP32's flash, together with the current position and the speed, so they
  survive power loss.

## How Alexa sees the device

The firmware uses [Sinric Pro](https://sinric.pro), a cloud service with its
own Alexa skill (the free plan covers 3 devices). The ESP32 keeps a connection
to the Sinric Pro server, so Alexa does not need to find it on the local
network: no multicast, router settings or specific Echo model involved.

The curtain is a Sinric Pro **Blinds** device:

- **On / off** moves to the matching end (open / closed, swapped by
  `INVERT_ON_OFF`).
- **Position 0-100%** moves to that opening; relative changes ("open the
  curtain a bit more") work too.
- When the motor stops, the firmware reports the real position back, so the
  Alexa app shows where the curtain is.
- The motor speed is set in the browser with `/speed` and saved.

### Setting up Sinric Pro

1. Create a free account at [sinric.pro](https://sinric.pro) (or in the
   Sinric Pro app).
2. **Devices > Add device**: name it as you will say it to Alexa (for
   example "Cortina"), type **Blinds**, and save. Copy its **Device ID**.
3. **Credentials**: copy the **App Key** and **App Secret**.
4. Flash the firmware. When the Sinric Pro credentials are missing, the
   ESP32 opens the `Curtain-Setup` network (password `curtain123`) even if
   WiFi is already saved. Connect to it from your phone, open
   **Configure WiFi**, pick your network, and fill in App Key, App Secret and
   Device ID at the bottom of the page.
5. In the Alexa app: **Skills**, search for **Sinric Pro**, enable it and log
   in with the Sinric Pro account. Alexa then discovers the curtain.

To change the credentials later, hold the button for 10 seconds: WiFi is
erased and the portal opens again with the saved values filled in.

## 3D-printed parts

The mechanical parts come from the
[Alexa Curtain Control System](https://www.thingiverse.com/thing:3174263) on
Thingiverse by DIY Machines (build guide on
[Instructables](https://www.instructables.com/Alexa-Curtain-Control-System-3D-Printable-and-Low-),
original firmware on [GitHub](https://github.com/DIY-Machines/alexa-cutrain-control)).
A printed housing clamps to the curtain pole and holds the motor; a printed
spindle on the motor shaft winds one line and unwinds the other, so the two
curtain halves are pulled open or closed together.

Note: the original design is built around a NEMA 17 stepper (A4988 driver),
and the housing has the NEMA 17 mounting pattern. Fitting the 28BYJ-48 used
here may need an adapter or a modified housing, and the spindle bore may need
adjusting for the 28BYJ-48's flatted 5 mm shaft.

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
| `INVERT_ON_OFF` | `false` | `true` makes "on" close and "off" open |
| `INVERT_MOTOR_DIRECTION` | `false` | Reverses rotation if the curtain moves the wrong way |
| `DEFAULT_TOTAL_STEPS` | `20000` | Travel used until the first calibration |
| `MOTOR_MIN_SPEED` / `MOTOR_MAX_SPEED` | `150` / `600` | Speed range in half-steps/s for `/speed` 1% / 100% |
| `DEFAULT_SPEED_PERCENT` | `100` | Speed used until one is set with `/speed` |
| `MOTOR_ACCELERATION` | `400` | Acceleration in half-steps/s² |
| `CONFIG_AP_NAME` / `CONFIG_AP_PASSWORD` | `Curtain-Setup` / `curtain123` | Network used to set up WiFi |
| `BATTERY_MODE` | `false` | `true` turns on all power saving below (battery); `false` keeps WiFi and CPU fully awake (mains power, most stable connection) |
| `CPU_FREQ_MHZ` | `80` / `160` | CPU clock while working; 80 MHz is the lowest that keeps WiFi working |
| `WIFI_POWER_SAVE` | `WIFI_PS_MIN_MODEM` / `WIFI_PS_NONE` | WiFi modem sleep mode (see Power consumption) |
| `ENABLE_LIGHT_SLEEP` | follows `BATTERY_MODE` | Automatic light sleep while the motor is stopped |
| `CPU_MIN_FREQ_MHZ` | `40` | Lowest clock used by frequency scaling |
| `IDLE_LOOP_DELAY_MS` | `100` | Sleep between checks while stopped; also the button polling interval |

## Flashing

With [PlatformIO](https://platformio.org/) installed (VS Code extension or CLI):

```sh
pio run -t upload
pio device monitor
```

The project uses the [pioarduino](https://github.com/pioarduino/platform-espressif32)
platform (Arduino core for ESP32 3.x and newer) instead of the stock one, because
the stock Arduino SDK is built without power management. `custom_sdkconfig` in
`platformio.ini` rebuilds the SDK with light sleep support, so the first build
takes several minutes; later builds are fast.

On every push, GitHub Actions builds the firmware and uploads `firmware.bin`
as a build artifact.

## First use

1. **WiFi and Sinric Pro:** on first boot the ESP32 creates the
   `Curtain-Setup` network (password `curtain123`). Connect from your phone,
   pick your network, enter its password and the Sinric Pro credentials (see
   [Setting up Sinric Pro](#setting-up-sinric-pro)).
2. **Alexa:** enable the Sinric Pro skill. The curtain shows up under the
   name given in the Sinric Pro portal. The serial monitor prints
   `[sinric] connected` once the ESP32 reaches the server.
3. **Calibration:** see below.

## Calibrating with the button

1. Put the curtain fully **closed** (or fully open).
2. Press the button. The LED blinks and the motor runs, at the saved speed, toward the side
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
| `/status` | Current state as JSON (includes the Sinric Pro connection) |
| `/open`, `/close`, `/stop` | Manual commands |
| `/speed?value=40` | Sets the speed (1-100%) |
| `/steps?value=12345` | Sets the travel without calibrating |
| `/steps?value=12345&position=closed` | Sets the travel and where the curtain is now (`open` or `closed`) |

## Power consumption

With `BATTERY_MODE true` the firmware is tuned for battery use:

- Motor coils are switched off whenever the motor is stopped.
- Bluetooth is shut down and its memory released.
- The CPU runs at 80 MHz instead of 240 MHz.
- WiFi uses modem sleep: the radio sleeps between router beacons.
- Automatic light sleep: while the motor is stopped, the CPU sleeps between
  beacons and wakes every `IDLE_LOOP_DELAY_MS` to check the button and the
  network. A power-management lock keeps the chip awake while the motor runs,
  so step timing stays steady.
- The LED stays off.

Alexa still needs the ESP32 connected to WiFi at all times. With light sleep
the ESP32 chip itself should average a few mA (to be measured on the real
device). On a DevKit board the power LED, USB-serial chip and voltage regulator
add a few mA of their own, which can end up being most of the draw; for long
battery life, remove the power LED or use a bare module with a low-quiescent
regulator.

Light sleep trade-offs:

- Alexa commands can take a little longer to start.
- A button press is noticed within `IDLE_LOOP_DELAY_MS` (100 ms by default).
- If light sleep cannot be enabled, the serial monitor prints
  `[power] light sleep unavailable` and the device keeps working without it. Each open or close costs little in comparison: the motor
draws about 240 mA for the length of the move.

`WIFI_PS_MAX_MODEM` saves a bit more but may make Alexa commands slow or drop
the Sinric Pro connection; test it before relying on it.

## Alexa does not find the curtain

- Serial monitor shows `[sinric] no credentials`: hold the button for 10 s
  and fill in App Key, App Secret and Device ID in the portal.
- `/status` shows `"sinric":"offline"`: the ESP32 cannot reach the Sinric Pro
  server; check the internet connection and the credentials. The serial
  monitor prints the library's error when the App Key or Secret is invalid.
- Connected but not in Alexa: check that the Sinric Pro skill is enabled with
  the same account, then ask "Alexa, discover devices".

## Alexa says "there was a problem" ("houve um problema")

Alexa shows this when the device does not answer in a few seconds or is
offline. To find out which:

1. **Serial monitor** (115200 baud, `SINRIC_DEBUG_LOG` on). Send the command
   from the Alexa app and look for:
   - `[alexa] ... power on` / `position N%` - the command reached the ESP32.
     If it never shows, the command is lost between Sinric Pro and the ESP32.
   - `[sinric] disconnected` or `[wifi] disconnected, reason N` - the
     connection dropped. Try `ENABLE_LIGHT_SLEEP false` and/or
     `WIFI_POWER_SAVE WIFI_PS_NONE` to see whether power saving is the cause.
   - `[boot] reset reason: brownout (low voltage)` right after the motor
     starts - the motor pulls the supply down and the ESP32 restarts. Power
     the ULN2003 from its own 5 V source (common GND) or use stronger
     batteries.
   - `[net] Sinric Pro offline` - the firmware stays fully awake until the
     connection is back, reconnects WiFi after 30 s and restarts the ESP32
     after 3 min offline (`WIFI_KICK_AFTER_MS`, `OFFLINE_RESTART_AFTER_MS`).
   - `ssl_client ... Certificate verification was skipped` is normal with
     Sinric Pro.
2. **`/status`** shows `reset_reason`, `uptime_s` (drops to 0 after a
   restart), `wifi_rssi` (below about -80 dBm is weak) and the Sinric Pro
   connection.
3. **Sinric Pro portal**: open the device and check its **Logs/Activity**: it
   lists each request from Alexa and whether the device answered.

## Known limitations

- The 28BYJ-48 has no end-stop sensor: if power drops while the motor is
  running, the saved position is where the move started. Recalibrate then.
- Alexa control needs internet access (Sinric Pro is a cloud service). The
  browser controls keep working on the local network without it.
