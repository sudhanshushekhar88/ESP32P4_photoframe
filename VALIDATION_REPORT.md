# Validation report — Digital Photo Frame V3

Date: 2026-12-22

## Automated checks

| Check | Result | Notes |
|---|---|---|
| Python syntax | PASS | `python3 -m py_compile tools/prepare_photos.py` |
| Photo preparation | PASS | 2 test images converted to 1280 x 800 baseline JPEG; JSON sidecars generated |
| Audio assets | PASS | Four 22.05 kHz, 16-bit PCM WAV files, 16 seconds each |
| TMP102 numeric conversion | PASS | 25.0 °C, -10.0 °C, -128.0 °C and 127.9375 °C vectors |
| Component manifest YAML | PASS | Parsed successfully with PyYAML |
| Partition layout | PASS | Final data partition ends at 0x2000000 (32 MiB) |
| ZIP archive | PASS | `unzip -t` reports no errors |
| ESP-IDF compilation | PASS | Stock ESP-IDF 6.0.2 build succeeded from `C:\piframe-build-src`; latest image is 2,095,008 bytes, with 80% of the 10 MiB app partition free. |
| Firmware flash / boot | PASS | The 2,095,008-byte image was flashed to ESP32-P4 revision 3.2 on COM3 (CH343); esptool verified the image hash. Display, touch, hosted transport, hotspot, and station connection started. TF mounted and the one-time format completed; `/sdcard/Photos` is ready. |
| Image extension handling | PASS (code/build) | Scanner accepts case-insensitive `.jpg`, `.jpeg`, and `.png`; UI normalizes extensions for the decoder. Physical image decoding still needs media testing. |
| USB OTG mass-storage detection | NOT DETECTED | The user confirmed a drive on the separate OTG Type-C port. The latest debug-enabled boot logged host/MSC startup but no USB attach, enumeration, MSC connect, or mount event, including after a post-flash unplug/replug. |
| Photo storage / slideshow bench test | PARTIAL | The TF card mounted and was formatted once; the scanner reports zero images under `/sdcard` because no files were uploaded during deployment. The seven previously noted images from `D:\test` were not copied, so image decoding and rendering remain unverified. |
| Local weather HTTPS | INCOMPLETE | Weather task now starts with a PSRAM-backed stack. The geolocation request reports no matching trusted root certificate, so weather display is not verified. |

## Fix made during re-check

TMP102 output is a signed 12-bit two's-complement sample in bits 15:4. The initial firmware shifted a signed 16-bit value and then applied a sign test to the wrong bit position. The implementation now masks to 12 bits and explicitly sign-extends before converting to Celsius.

The slideshow task previously failed to start when created after Wi-Fi, while moving it earlier made the 8 KiB weather task run out of internal RAM. Both background tasks now allocate stacks from PSRAM with an internal-RAM fallback. The latest boot confirms both task starts. The photo scanner now searches the mounted storage root recursively so an empty `Photos/` directory does not prevent discovery under `DCIM/` or other folders. USB enumeration debug logs are enabled while the default app log level remains INFO.

The TF mount follows Espressif's ESP-Hosted shared-controller workaround: Hosted initializes the P4 controller once, and the TF mount adds Slot 0 without trying to initialize a second controller. The default P4 slot map is used. The first successful mount exposed an overlong NVS key (`tf_format_attempted`); shortening it to `tf_fmt_state` fixed the setup path. The 2026-12-22 boot confirms that the card mounted, the one-time format completed, and `/sdcard/Photos` was created.

## Pin mapping note

The GPIO-to-header assignment used by `main/dpf_config.h` is:

- GPIO48 → physical header pin 1 (fan MOSFET gate)
- GPIO47 → physical header pin 3 (IR receiver OUT)
- GPIO52 → physical header pin 4 (TMP102 SCL)
- GPIO46 → physical header pin 5 (TMP102 SDA)

Use the Waveshare schematic and board revision silkscreen as the electrical authority. The pin numbers here are the board's expansion-header numbering, not Raspberry Pi HAT signal conventions.

## Release status

Compilation, flashing, and stable boot verification succeeded. The original SDMMC controller allocation error is fixed, but the card still does not respond to Slot 0 initialization, including in a separate read-only Waveshare probe. No format, upload, or image rendering was performed. USB OTG still has no host attach event, and weather remains blocked by certificate verification. Do not treat this as fully functionally validated. Do not attach the 2S2P battery pack directly to the board battery header based only on connector shape; the custom UPS/power path is not controlled by this application firmware.
