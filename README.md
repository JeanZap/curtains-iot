# Alexa-controlled curtain

Firmware for an ESP32 (30-pin DevKit) that opens and closes a curtain with a
28BYJ-48 stepper motor and ULN2003 driver, controlled by Alexa.

- **"Alexa, turn on curtain"** opens it; **"Alexa, turn off curtain"** closes it.
- **"Alexa, set curtain to 30%"** sets the opening/closing speed (1% = slowest,
  100% = fastest). It does not move the curtain; the next on/off uses it.
- A feature toggle (`INVERT_ON_OFF`) swaps on and off.
- The travel (number of steps) is calibrated with a button and saved in the
  ESP32's flash, together with the current position and the speed, so they
  survive power loss.

## How Alexa sees the device

The firmware uses [Espalexa](https://github.com/Aircoookie/Espalexa), which
makes the ESP32 pose as a Philips Hue bulb on the local network. No account,
cloud or skill is needed: the Echo only has to be on the same WiFi network.

Because it is a dimmable "light", it has a brightness on top of on/off. The
firmware uses the brightness as the motor speed:

- **On / off** moves the curtain to the matching end (open / closed, swapped by
  `INVERT_ON_OFF`) at the saved speed.
- **Brightness** maps 1-100% to `MOTOR_MIN_SPEED`..`MOTOR_MAX_SPEED` and is
  saved. Changing it while the curtain moves changes the speed on the fly.
- Changing the brightness **never starts a move**. When the "light" is off,
  Alexa sends "turn on" together with the new brightness, and the firmware
  cannot tell that apart from a plain speed change, so it treats both as a
  speed change only. It then reports the real on/off state back to Alexa.
- Alexa shows the device as off only while the curtain is fully at the "off"
  end (closed by default); stopped anywhere else, it shows as on.

In the Alexa app you can create routines such as
"Alexa, open the curtain" → turn on Curtain. Keep the device type as a light:
changing it to "Plug" or "Switch" hides the brightness (speed) control.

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
| `ALEXA_DEVICE_NAME` | `"Cortina"` | Name you say to Alexa |
| `INVERT_ON_OFF` | `false` | `true` makes "on" close and "off" open |
| `INVERT_MOTOR_DIRECTION` | `false` | Reverses rotation if the curtain moves the wrong way |
| `DEFAULT_TOTAL_STEPS` | `20000` | Travel used until the first calibration |
| `MOTOR_MIN_SPEED` / `MOTOR_MAX_SPEED` | `150` / `800` | Speed range in half-steps/s for brightness 1% / 100% |
| `DEFAULT_SPEED_PERCENT` | `100` | Speed used until the first brightness command |
| `MOTOR_ACCELERATION` | `400` | Acceleration in half-steps/s² |
| `CONFIG_AP_NAME` / `CONFIG_AP_PASSWORD` | `Curtain-Setup` / `curtain123` | Network used to set up WiFi |
| `CPU_FREQ_MHZ` | `80` | CPU clock while working; 80 MHz is the lowest that keeps WiFi working |
| `WIFI_POWER_SAVE` | `WIFI_PS_MIN_MODEM` | WiFi modem sleep mode (see Power consumption) |
| `ENABLE_LIGHT_SLEEP` | `true` | Automatic light sleep while the motor is stopped |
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

1. **WiFi:** on first boot the ESP32 creates the `Curtain-Setup` network
   (password `curtain123`). Connect from your phone, pick your network and
   enter its password.
2. **Alexa:** within 5 minutes of power-up, say "Alexa, discover devices"
   (or use the app). The curtain should show up under the name from
   `ALEXA_DEVICE_NAME`. If the 5 minutes are over, open `/discover` in a
   browser first. See [Alexa does not find the curtain](#alexa-does-not-find-the-curtain).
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
| `/status` | Current state as JSON |
| `/open`, `/close`, `/stop` | Manual commands |
| `/speed?value=40` | Sets the speed (1-100%), same as the Alexa brightness |
| `/discover` | Keeps WiFi fully awake for 5 minutes so Alexa can find the device (`/discover?seconds=600` for longer) |
| `/steps?value=12345` | Sets the travel without calibrating |
| `/steps?value=12345&position=closed` | Sets the travel and where the curtain is now (`open` or `closed`) |

## Power consumption

The firmware is tuned for battery use:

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
- Device discovery uses multicast, which a sleeping chip may miss. To avoid
  that, the device stays fully awake for `DISCOVERY_WINDOW_S` (5 minutes)
  after boot and after opening `/discover`.
- A button press is noticed within `IDLE_LOOP_DELAY_MS` (100 ms by default).
- If light sleep cannot be enabled, the serial monitor prints
  `[power] light sleep unavailable` and the device keeps working without it. Each open or close costs little in comparison: the motor
draws about 240 mA for the length of the move.

`WIFI_PS_MAX_MODEM` saves a bit more but may make Alexa discovery and commands
slow or unreliable; test it before relying on it.

## Alexa does not find the curtain

Alexa finds the curtain the way it finds a Philips Hue bridge: the Echo sends
an SSDP search (UDP multicast to 239.255.255.250:1900), the ESP32 answers, and
the Echo then reads `http://<esp32-ip>/description.xml` and `/api/...` on
port 80. Check, in this order:

1. **Discovery window.** Open `http://<esp32-ip>/discover`, then say
   "Alexa, discover devices" within 5 minutes.
2. **Serial monitor** (115200 baud, `ALEXA_DEBUG_LOG` on):
   - `[alexa] FAILED to join SSDP multicast` - firmware/network problem.
   - Nothing after "discover devices" - the Echo's search never reached
     the ESP32 (network, see below).
   - `Got UDP!` and `Responding search req...` but no `[http] GET /api...`
     line - the ESP32 answered but the Echo did not follow up; usually an
     Echo model that does not support local Hue discovery.
   - `[http] GET /api/...` lines - discovery worked on the network side; try
     the Alexa app (Devices > + > Add device > Other > Discover devices).
3. **Network:** Echo and ESP32 on the same network and subnet (not a guest
   network), "AP/client isolation" off on the router, multicast/IGMP snooping
   not blocking SSDP. A mesh or a dual-band router with separate 2.4/5 GHz
   names can also split them.
4. **Echo model:** local discovery needs an Echo that can act as a Hue
   bridge controller (it has worked on Echo Dot 2nd-4th gen and Echo with a
   built-in hub). Some newer or smaller models do not discover emulated Hue
   devices at all. In that case the fix is a cloud skill (e.g. Sinric Pro)
   instead of Espalexa.
5. **Device name:** use a name with no special characters, and if a device
   with the same name was added earlier, delete it in the Alexa app first.

## Known limitations

- The 28BYJ-48 has no end-stop sensor: if power drops while the motor is
  running, the saved position is where the move started. Recalibrate then.
- Alexa must be on the same local network as the ESP32.
