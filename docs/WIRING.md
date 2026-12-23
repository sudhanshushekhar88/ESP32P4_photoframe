# Digital Photo Frame V3 — external wiring guide

The Waveshare display, touch controller, ESP32-P4, ESP32-C6, ES8311 audio circuit and microSD interface remain integrated on the development board. Do not solder to the MIPI-DSI FFC or the onboard audio/SD pins.

The following external circuits are used by this firmware. GPIO assignments are in `main/dpf_config.h` and correspond to the exposed 40-pin expansion header mapping for the Waveshare ESP32-P4 WiFi6 LCD X family. Check the silkscreen and official pinout for your exact board revision before soldering.

## 1. Pin map used by the firmware

| Function | ESP32-P4 GPIO | Expansion header physical pin | Firmware macro |
|---|---:|---:|---|
| Fan MOSFET gate | GPIO48 | 1 | `DPF_FAN_GATE_GPIO` |
| IR receiver OUT | GPIO47 | 3 | `DPF_IR_RX_GPIO` |
| TMP102 SDA | GPIO46 | 5 | `DPF_TMP102_SDA_GPIO` |
| TMP102 SCL | GPIO52 | 4 | `DPF_TMP102_SCL_GPIO` |
| TMP102 VCC | 3.3 V | Pin 40 (or pin 24) | — |
| TMP102 GND | GND | Pin 2 (or pin 7) | — |
| IR receiver VCC | 3.3 V | Pin 40 (or pin 24) | — |
| IR receiver GND | GND | Pin 2 (or pin 7) | — |

Do not use the onboard I²C pins GPIO7/GPIO8 for the external TMP102: those are already used by board peripherals such as the ES8311 and touch/display circuitry. The firmware creates a separate I²C bus on GPIO46/GPIO52.

## 2. Fan driver (5 V, two-wire fan)

Use a 5 V 40 mm fan and a logic-level N-channel MOSFET suitable for low-side switching. The ESP32 GPIO drives only the MOSFET gate.

```text
Regulated +5 V  ------------------------ Fan +
                                            Fan - -------- MOSFET DRAIN
ESP32 GPIO48 ---- 100 ohm ---------------- MOSFET GATE
                       |                         |
                     100k ohm                    |
                       |                         |
GND ------------------+---------------- MOSFET SOURCE
GND ------------------------------------------------ ESP32 GND
```

- Fit a 100 Ω series gate resistor and 100 kΩ gate-to-ground pull-down.
- Fan positive goes to the regulated 5 V rail; fan negative goes to the MOSFET drain.
- MOSFET source goes to system ground.
- Use a MOSFET specified for low on-resistance at a 2.5–3.3 V gate drive.
- The fan's 5 V rail and the controller ground must be common.
- Do not power the fan from an ESP32 GPIO or a 3.3 V sensor rail.
- The firmware provides ON/OFF control with hysteresis: ON at 45 °C, OFF at 40 °C. If TMP102 communication fails, the fan is held ON as a fail-safe.

## 3. TMP102 temperature sensor

Use a TMP102 breakout that supports 3.3 V logic.

| TMP102 breakout | Connect to |
|---|---|
| VCC | 3.3 V |
| GND | GND |
| SDA | GPIO46 (header pin 5) |
| SCL | GPIO52 (header pin 4) |
| ADD0 | GND or default address strap, giving 0x48 |

- The default firmware address is 0x48.
- The official board pinout identifies physical header pin 1 as GPIO48, pin 3 as GPIO47, pin 5 as GPIO46 and pin 4 as GPIO52. See the Waveshare [pinout documentation](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-X) and confirm the silkscreen orientation before connecting wires.
- If the breakout has no onboard pull-ups, add 4.7 kΩ from SDA to 3.3 V and 4.7 kΩ from SCL to 3.3 V.
- Attach the sensor to a stable internal air location near the board/regulator, not directly to the hot fan exhaust and not against the battery cells.

## 4. IR receiver

Use a demodulating 38 kHz receiver such as VS1838B. Connect the module according to its printed pin labels; the pin order differs between breakout boards.

| IR receiver | Connect to |
|---|---|
| VCC | 3.3 V |
| GND | GND |
| OUT / DATA | GPIO47 (header pin 3) |

Place the receiver behind a small dark infrared-transparent window in the front bezel. Avoid placing it directly behind opaque tinted acrylic or beside a high-current switching converter.

The firmware expects standard NEC frames. Default command bytes are configurable through `idf.py menuconfig`. Use the serial monitor to identify actual command bytes from your handset.

## 5. USB flash drive and microSD

- Use the board's separate **USB 2.0 OTG Type-C** connector with a USB-C OTG-to-USB-A female adapter.
- Flash/program firmware through the separate USB-UART Type-C connector.
- Format the USB drive as FAT32 for this USB MSC implementation; exFAT and NTFS are not supported.
- Insert a microSD card in the onboard TF slot for secondary photos/music fallback.
- If the USB drive draws more current than the OTG port can supply, use a powered USB hub.
- USB insertion is handled while the frame is running: the drive is mounted and the slideshow is rescanned automatically.

## 6. Startup and shutdown behavior

- Applying power boots the firmware and starts the slideshow automatically.
- The touchscreen **POWER OFF** button is fixed at the bottom-right of the display. It turns off the backlight and enters ESP32 deep sleep.
- Deep sleep is a software standby state. A genuine battery disconnect requires an external power-latch circuit; do not connect one to an unverified GPIO or battery header.

## 7. Speaker / audio

Use the board's onboard ES8311 codec and speaker output. Connect an 8 Ω, 2 W speaker to the board's marked speaker connector, observing its connector and polarity. Check whether the Hubtronics bundle includes the speaker; purchase it separately if it does not. Do not connect a passive speaker directly to a GPIO.

## 8. Battery / UPS safety

The firmware controls the fan and playback, but it does not control the battery charger or UPS power path. The board's two-pin battery header must not be assumed to accept a 2S2P (8.4 V maximum) pack. Confirm the exact battery-header voltage and board charging circuit from the schematic before using it.

For the auxiliary modules, use the board's 3.3 V header supply (pin 40 or 24) only for the low-current TMP102/IR receiver. Keep the 5 V fan on a separately fused 5 V rail sized for its startup current; connect its supply ground to the ESP32-P4 system ground. Do not assume the expansion-header 5 V pin can support the fan plus the rest of the system without a measured power budget.

For the previously planned 2S2P backup, retain a separate correctly engineered and fused 2S lithium-ion pack/BMS/charger/UPS design and feed the development board only with its specified regulated input. Do not solder to 18650 cells; use a professionally spot-welded pack.

## 9. Pre-power checks

1. With all power disconnected, check fan MOSFET source/drain/gate orientation.
2. Confirm no short between 5 V and GND or 3.3 V and GND.
3. Confirm TMP102 supply is 3.3 V and address straps produce 0x48.
4. Confirm the IR receiver is powered at 3.3 V and OUT is not shorted to 5 V.
5. Check the fan is connected to the 5 V rail through the MOSFET, not directly to GPIO48.
6. Power the board from its normal regulated input and verify the 3.3 V logic rail before connecting sensor modules.
7. Test the sensor and fan before fitting the rear enclosure.
