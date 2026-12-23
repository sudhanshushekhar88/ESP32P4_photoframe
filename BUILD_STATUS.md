# Build status — 2026-12-23

## Deployed firmware

- Target: Waveshare ESP32-P4-WIFI6-Touch-LCD-X, ESP32-P4 revision v3.2.
- ESP-IDF: v5.5.5. Component Manager resolved `esp_hosted` 1.4.7 and `esp_wifi_remote` 0.14.5, matching the board's ESP32-C6 hosted SDIO firmware path.
- Generated configuration selects ESP32-C6 as the Wi-Fi Remote slave and SDIO as the host interface.
- Build: `C:\piframe-build-src\build\digital_photo_frame_v3.bin`, 2,106,768 bytes. Build completed successfully; the app partition has 80% free.
- Flash: bootloader, partition table, and application were written to COM3 and hash-verified by esptool.

## Boot evidence

- ESP-Hosted connected to the C6 over the P4 SDIO bus and received the peripheral INIT event.
- The former `esp_wifi_init` invalid-argument failure is gone. The setup hotspot starts as `PhotoFrame-7CB3` at `http://192.168.4.1`.
- Wi-Fi startup registers the setup page, credential save, photo upload/list, and music upload/list routes before reporting the hotspot ready.
- The setup portal starts on port 80, and the AP-start event is logged. In a direct serial capture after flashing, there was one P4 boot and no panic or repeating reboot during the 16-second capture.
- The display is rotated 90 degrees for landscape. Touch input now uses the matching axis swap/mirror transform; the Wi-Fi setup Close action hides its panel instead of deleting the parent during LVGL event dispatch.
- The laptop's nearby-network scan did not list `PhotoFrame-7CB3`, despite the AP-start event. A client has not joined and the HTTP portal has not yet been reached, so hotspot visibility and phone/laptop access remain unresolved.
- The board uses an ESP32-C6-MINI-1U module. Check that its external antenna and connector are attached correctly; an AP-start event only confirms that firmware requested the radio to start, not that RF is reaching clients. The C6 supports 2.4 GHz Wi-Fi.
- The TF card mounts at `/sdcard`. An internal 4 KiB SDMMC DMA buffer is reserved before display, USB, and Wi-Fi startup; the boot log then indexed 29 JPEG files and selected the first slideshow image.
- The earlier SDMMC DMA allocation failure no longer occurs.

## Setup and media

- Scan the QR on the display to join the PhotoFrame hotspot. Open `http://192.168.4.1`; if the phone warns that the hotspot has no Internet, stay connected.
- Hotspot SSID: `PhotoFrame-7CB3`; password: `PhotoFrame_2026`. The SSID was not visible in the laptop's latest scan, so do not treat portal access as verified until a client can join and load the page.
- The portal accepts JPG, JPEG, and PNG photos and converts them in the browser to frame-sized JPEG files in `/sdcard/Photos`.
- Music upload and playback currently support PCM 16-bit WAV files (mono or stereo) in `/sdcard/Music`.
- Saving a home Wi-Fi profile is implemented, and the setup hotspot is configured to remain enabled. A home-router connection and Internet access have not been verified because no router credentials were entered during deployment.
- No phone/laptop HTTP upload or audio playback was performed during this boot check. The device log proves card mount and photo indexing; a visual decode check and actual upload/playback still need a client-side session.
- USB OTG remains a slideshow fallback. Wi-Fi uploads target the TF card.

## Rebuild and deploy on this Windows machine

The original workspace has a path with spaces, so build from the synced no-space clone at `C:\piframe-build-src`. The source workspace is `C:\Users\sudha\Downloads\ESP_PhotoFrame-main\ESP_PhotoFrame-main`.

Use ESP-IDF 5.5.5 and its installed Python environment. After editing the workspace, sync its `main` folder, `CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv`, and root manifest to the build clone, then run `idf.py build`. For deployment, run `idf.py -p COM3 flash`. COM3 was released after the boot capture.

Do not flash a generic ESP32-C6 image. The P4/C6 hosted firmware is a separate board-specific image; the deployed P4 firmware now connects to the factory C6 over SDIO.

## References

- [Waveshare Wi-Fi networking example](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-X/ESP-IDF#4-wifi-networking-example)
- [Waveshare P4/C6 hosted Wi-Fi compatibility note](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X/blob/main/docs/p4-c6-hosted-wifi.md)
- [Waveshare product page](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-X)
