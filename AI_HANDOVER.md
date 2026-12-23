# ESP PhotoFrame AI Handover

Last updated: 2026-12-23

This file is the compact working brief for another AI or developer taking over this firmware. Read it before editing, building, flashing, or changing the ESP32-C6 radio firmware.

## Workspace and hardware

- Source project: `C:\Users\sudha\Downloads\ESP_PhotoFrame-main\ESP_PhotoFrame-main`
- Board: Waveshare ESP32-P4-WIFI6-Touch-LCD-X, ESP32-P4 revision 3.2, with the board's ESP32-C6 Wi-Fi coprocessor connected over SDIO.
- Flash/serial port: COM3. The COM3 monitor must be closed before flashing or using the media-transfer client.
- Storage: onboard TF card mounted at `/sdcard`; photos in `/sdcard/Photos`, WAV audio in `/sdcard/Music`.
- Setup AP: SSID is `PhotoFrame-` followed by the last two MAC bytes (current unit: `PhotoFrame-7CB3`); password `PhotoFrame_2026`; portal `http://192.168.4.1`.
- The latest observed AP boot assigned an iPhone `192.168.4.2`. The earlier serial capture also showed STA association with the configured router. This confirms Wi-Fi association/DHCP, but does not replace a fresh HTTP upload and credential-persistence check.

## Current source and recent fixes

- `main/wifi_mgr.c`: fresh ESP-Hosted AP/STA setup; explicit ESP-NETIF attach/start glue; DHCP; phone portal; photo/music upload; TF file list and delete; Wi-Fi profile configuration and NVS persistence. Wi-Fi profile writes now commit and read back both strings before reporting success. A successful POST redirects back to the portal, whose status poll reports save/connect state. A saved profile is loaded at boot.
- `main/ui.c`: setup and upload QR panels, photo UI and status overlays. Wi-Fi status updates stay inside the open setup panel so they cannot cover its Close control. Close hides both setup and floating status panels. Portrait photos use the same image in a full-screen cover backdrop with a speed-optimized LVGL blur; the centered portrait remains sharp. Landscape photos have no blurred backdrop.
- `main/music_mgr.c`: WAV playback. Fixed a playback bug: `esp_codec_dev_write()` returns `ESP_CODEC_DEV_OK` on success, not the number of bytes written; the old comparison stopped playback at the first audio buffer. Write failures now get an error log.
- `main/storage_mgr.c`: TF `/Music` now takes precedence over USB `/Music`, so an attached USB drive with an empty Music folder cannot hide WAV files uploaded to the TF card.
- `main/serial_photo_transfer.c` and `tools/serial_photo_transfer.py`: COM3 transfer protocol and client. Current receiver/client baud is 921600, despite older README text that says 115200. Client avoids toggling DTR/RTS, waits longer for ACKs, and supports JPG/JPEG/PNG/JSON/WAV up to 16 MiB per file.
- `sdkconfig.defaults`: `CONFIG_ESP_HOSTED_MEMPOOL_PREFER_SPIRAM=y` reserves more internal DMA heap and prevents the previous ESP-Hosted SDIO RX allocation panic.
- Large JPEG handling: the app's `esp_lv_decoder` managed dependency was patched to use the software JPEG decoder's display-sized scale for photos larger than the panel. This preserves the original file bytes on TF while avoiding a full-resolution RGB output allocation. Standard JPEG support is baseline JPEG; progressive JPEG is unsupported. PNG decoding does not use this JPEG scale path.

## Large JPEG dependency patch

ESP-IDF supplies `esp_lv_decoder` as a managed dependency, so the patch is not in the firmware source tree itself. The repeatable patcher is at the workspace root: `..\tools\patch_large_jpeg_decoder.py`.

After Component Manager has fetched `esp_lv_decoder`, apply it before building:

```powershell
py ..\tools\patch_large_jpeg_decoder.py `
  C:\dpf_deploy_20261222\managed_components\espressif__esp_lv_decoder\src\lvgl9\esp_lv_decoder.c
```

The patcher is idempotent. If using a different build directory, pass that build's managed-component source path. The decoder loads the compressed JPEG into PSRAM, so the file must still fit in currently free PSRAM; no real 7 MB or 20 MB sample has yet been visually tested on this device.

## Latest build and deployment

- Latest build used ESP-IDF 6.0.2, Python environment `C:\Espressif\tools\python\v6.0.2\venv`, build directory `C:\dpf_deploy_20261222\build_wifi_fix2`.
- Latest firmware binary: `C:\dpf_deploy_20261222\build_wifi_fix2\digital_photo_frame_v3.bin` (2,192,048 bytes, including the portrait backdrop blur).
- Latest build succeeded and the COM3 flash completed with esptool hash verification. The serial monitor was closed afterward.
- `C:\dpf_deploy_20261222` is a separate deployment/build tree, not the source project. Sync changed project files into its `main` directory before building. The Wi-Fi/UI/music/storage files from the most recent fixes were synced there.

PowerShell build command (from `C:\dpf_deploy_20261222`):

```powershell
$env:IDF_PATH='C:\esp\v6.0.2\esp-idf'
$env:IDF_TOOLS_PATH='C:\Espressif'
$env:IDF_PYTHON_ENV_PATH='C:\Espressif\tools\python\v6.0.2\venv'
$env:ESP_IDF_VERSION='6.0'
$env:PATH='C:\Espressif\tools\cmake\4.0.3\bin;C:\Espressif\tools\ninja\1.12.1;C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin;C:\Espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin;C:\Espressif\tools\python\v6.0.2\venv\Scripts;' + $env:PATH
python.exe C:\esp\v6.0.2\esp-idf\tools\idf.py -B build_wifi_fix2 -D SDKCONFIG=build_wifi_fix2/sdkconfig build
python.exe C:\esp\v6.0.2\esp-idf\tools\idf.py -B build_wifi_fix2 -D SDKCONFIG=build_wifi_fix2/sdkconfig -p COM3 flash
```

Avoid `erase-flash` and do not erase NVS: Wi-Fi credentials are stored there. The app partition has ample space; the latest app binary is about 2.2 MB in a 10 MB app partition.

## Relevant media tools and constraints

- `tools/serial_photo_transfer.py` in this project transfers supported media over COM3. Close monitor first. Default port is COM3 and default baud is 921600. Max size is 16 MiB per item. A few generated WAVs from `D:\Music` are under the workspace-root `tools\music_wav_upload`; those are mono, 16 kHz, PCM 16-bit WAVs suitable for the current player.
- Workspace-root `tools\copy_media_to_tf.ps1` copies media to a Windows-mounted TF volume; it does not format or delete files. Supply a drive letter, a photo folder, and optional WAV folder.
- The Wi-Fi portal accepts photo and WAV uploads up to 64 MiB per file and writes originals directly to TF. The serial protocol's 16 MiB cap does not apply to portal uploads.
- Music currently supports PCM 16-bit mono/stereo WAV only. MP3 files are not decoded by firmware.

## Next verification tasks

1. Join the current AP from a phone, open `http://192.168.4.1`, POST known 2.4 GHz router credentials, confirm the page returns to the portal and reports connection state, then reboot and check the serial log for `Loaded saved Wi-Fi profile for ... from NVS`.
2. Confirm the setup panel's Close button works while Wi-Fi status changes. Reopen the setup panel from the on-screen Wi-Fi control.
3. Listen for a WAV track from `/sdcard/Music`. Serial logs should show `Playing ...`; if silent, capture `music_mgr` logs and check ES8311/I2S open/write failures. Confirm TF tracks are selected when USB is attached.
4. Visually test a baseline JPEG around 7 MB and another around 20 MB. Check that the source files remain unchanged. Also test a normal small JPEG and portrait layout. Do not claim all image types/sizes are validated until this is done.
5. Verify the web portal's upload, file listing, and delete actions from iPhone Safari. DHCP success alone does not prove HTTP works.

## Operational notes

- Serial monitor at 115200 shows normal early boot output; the firmware switches UART0 to 921600 for the media receiver, so use 921600 for receiver/runtime output. If opening at 921600 from reset, early boot text can look garbled until the app switches baud.
- Do not run monitor and serial transfer concurrently; both need exclusive COM3 access.
- Keep the board's external C6 antenna connected. Do not flash generic ESP32-C6 firmware: the C6 coprocessor image is separate and must match this board's ESP-Hosted firmware.
- `BUILD_STATUS.md` and parts of `README.md` contain older validation notes and can conflict with current 6.0.2 deployment details. Prefer the latest source, build command, and facts in this handover when they differ.
