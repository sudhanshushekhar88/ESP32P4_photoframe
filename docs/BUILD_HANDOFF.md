# ESP32-P4 Photo Frame Build and Deployment Handoff

## Current result

- Board: Waveshare ESP32-P4-WIFI6-Touch-LCD-X, P4 revision v3.2.
- Host ESP-IDF: v5.5.5. The manifest resolves `esp_hosted` 1.4.7 and `esp_wifi_remote` 0.14.5 for the onboard ESP32-C6.
- The generated configuration selects C6 and SDIO. Boot logs confirm the C6 link, peripheral INIT event, and setup hotspot startup at `http://192.168.4.1`.
- The portal's six routes are registered at startup: home, save Wi-Fi credentials, upload/list photos, and upload/list music.
- The HTTP server reports port 80 and the C6 reports AP start. A direct serial capture after deployment showed one boot and no panic/reboot loop during its 16-second window. The Wi-Fi setup panel Close action now hides the panel safely; touch uses the 90-degree landscape transform.
- The laptop's latest Wi-Fi scan did not show `PhotoFrame-7CB3`. No client joined, so the page is not yet verified from a phone/laptop. The AP-start log confirms software startup, not successful RF visibility. Check the ESP32-C6-MINI-1U external antenna and connector; the board Wi-Fi is 2.4 GHz.
- The TF card mounts at `/sdcard`. A 4 KiB internal DMA buffer is reserved before the display, USB host, and Wi-Fi start. Boot indexed 29 JPEG files and selected the first slideshow image.
- Latest firmware: `C:\piframe-build-src\build\digital_photo_frame_v3.bin` (2,106,768 bytes). Build passed and the P4 bootloader, partition table, and app were flashed to COM3 with esptool hash verification.
- COM3 monitor is closed and available.

## User setup

Hotspot credentials are `PhotoFrame-7CB3` / `PhotoFrame_2026`. Once a client can see and join it, open `http://192.168.4.1`; stay connected if the client warns that this local hotspot has no Internet. Use the portal to upload JPG/JPEG/PNG photos or PCM 16-bit WAV music. Photos are resized and re-encoded as JPEG in the browser before being written to `/sdcard/Photos`; supported audio is stored in `/sdcard/Music`. The latest laptop scan could not see the hotspot, so client portal access and uploads remain unverified.

The portal can save home Wi-Fi credentials, and the setup hotspot remains active after station connection. A home-router association, client upload, actual image decode, and audio playback were not exercised during the deployment boot check.

## Build and flash

The source workspace is:

```text
C:\Users\sudha\Downloads\ESP_PhotoFrame-main\ESP_PhotoFrame-main
```

Build from the synced no-space clone because the original path contains spaces:

```text
C:\piframe-build-src
```

Use ESP-IDF 5.5.5 and its Python environment. When workspace sources change, sync `main`, `CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv`, and the root component manifest into `C:\piframe-build-src`, then run:

```powershell
idf.py build
idf.py -p COM3 flash
```

Recheck the assigned COM port if the board is reconnected. USB-to-UART is for flashing and serial logs; the separate USB OTG port is for a storage drive.

Do not flash a generic ESP32-C6 image. The C6 firmware is separate from the P4 application; the deployed app works with the board's factory C6 firmware over SDIO.

## Hardware and software references

- [Waveshare Wi-Fi networking example](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-X/ESP-IDF#4-wifi-networking-example)
- [Waveshare P4/C6 hosted Wi-Fi compatibility note](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X/blob/main/docs/p4-c6-hosted-wifi.md)
- [Waveshare product page](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-X)
