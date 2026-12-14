# Tab5 Native HMI

Native ESP-IDF application for the M5Stack Tab5, using Espressif's Tab5 BSP and LVGL. This project was started as a clean base rather than adapting the previous Brookesia application.

## Platform

- ESP-IDF 6.1.1.
- `espressif/m5stack_tab5` 1.3.4, pinned by the component manifest and lock file.
- Target: ESP32-P4; tested on chip revision v1.3 and Tab5 board version 3.
- Flash: 16 MiB. PSRAM: 32 MiB at 200 MHz.
- BSP display and touch controller: ST7121 / ST712x.
- UI canvas: 1280 x 720 landscape, using `LV_DISPLAY_ROTATION_90`.
- Default UI language: Simplified Chinese. English is available through the project Kconfig choice.

## Application shell

The home page has five touchable entries: Xiaozhi voice assistant, music, pictures, device control, and settings. Each entry opens its own page with a return button. The Settings page starts the one-shot hardware diagnostic task. Music and Pictures scan the root of mounted SD and USB-A volumes asynchronously. Music lists WAV, OGG, and Opus files with a visible Play button; Pictures lists JPEG files with a visible Preview button.

Opening the Xiaozhi page starts hands-free conversation; leaving it disconnects. The Reactivate button gives a persistent acknowledgement when Xiaozhi is already listening or a connection attempt is underway, and queues a fresh connection only from an inactive state.

Chinese text is built into two LVGL subset fonts at 22 px and 28 px. The font generator is `tools/generate_ui_fonts.ps1`; it uses Noto Sans SC and emits uncompressed 4 bpp bitmaps to match this project's LVGL configuration. The generator includes CJK/full-width characters found in application C/H sources, including the `输` glyph used by Wi-Fi password feedback and the `定` glyph used by Device Control. Media filenames are checked against the subset font; unsupported code points are displayed as `?` to avoid missing-glyph boxes. Font attribution and the OFL license are in `main/fonts/NOTICE.txt` and `main/fonts/OFL.txt`. The `输` glyph exists in both generated fonts, but its rendering in the Wi-Fi status text still needs a final on-device check.

WAV playback accepts RIFF/WAVE PCM, 48 kHz, mono, signed 16-bit audio. OGG playback uses Espressif's simple decoder with Vorbis and Opus enabled; decoded output must be 16-bit PCM with one or two channels. Playback is streamed from the mounted volume, and the user confirmed OGG audio output on the Tab5. The default codec volume is 50; the earlier 440 Hz diagnostic used volume 25 and the user reported it sounded very quiet. JPEG viewing uses LVGL's Tiny JPEG decoder and the stdio filesystem driver mapped to the mounted VFS. The user confirmed a full JPEG preview from USB. Tiny JPEG supports baseline JPEG only; progressive JPEG files are not supported.

## Hardware-path status

| Path | Current result |
| --- | --- |
| Display and rotation | Initialized at 1280 x 720 landscape. |
| Touch | Earlier on-device checks recorded navigation to all five modules. The latest boot revalidated shell startup; the user confirmed Xiaozhi title/status glyphs and media-page controls in prior runs. |
| Audio | The user confirmed a successful Xiaozhi round trip and automatic multi-turn conversation. Serial logs show successful Opus decode/speaker writes, 64 frames, and zero decode/write errors. The 12 KiB playback task retained a 2,136-byte high-water mark after decode. One earlier burst filled the 8-packet receive queue and dropped one packet; repeated, longer playback is still needed to measure queue and stack margin. |
| SD storage | SDMMC mount and file browsing have not been verified because no microSD card was available for the latest check. Formatting is disabled; no card data is written by the probe. |
| Network | ESP-Hosted initialized the onboard ESP32-C6 and scanned 18 APs; saved Wi-Fi credentials also connected successfully in the latest voice test. The C6 reports firmware version `0.0.0` against host `3.1.0` and emits a version-mismatch warning, but the scan succeeded in compatible streaming mode. C6 firmware was not flashed. |
| Keyboard and Wi-Fi setup | The official Tab5 70-key keyboard and the LVGL on-screen keyboard are implemented and have appeared on device. The user reports special editing keys such as Delete work; exact Backspace/Delete behavior and final password-entry flow still need a focused confirmation. The `输` glyph in Wi-Fi password feedback also needs a final visual check. Serial traces record edit actions and counts without logging text or credentials. |
| Music and pictures | USB root scanning, WAV playback, OGG/Opus decoding, and JPEG preview are wired. The user confirmed OGG playback produces sound and a JPEG preview displays fully from USB. SD was not inserted during those checks. WAV is limited to 48 kHz mono PCM/16-bit; OGG output is limited to 16-bit mono/stereo; JPEG preview is baseline-only. |
| Xiaozhi MCP and machine control | Native Xiaozhi transport and two MCP tools initialize. The user confirmed an MCP brightness adjustment; serial logs recorded two MCP tool calls. Reactivate feedback persists without replacing an active conversation, and COM4 logs plus user confirmation show automatic listening resumes after TTS. One later listen window ended with `ESP_ERR_TIMEOUT (udp_probe_timeout)` after successful earlier UDP RTT probes; its cause remains under investigation. External machine-control protocol remains unspecified. |

## Open work

- Verify SDMMC mount, media scan, and file reads when a FAT32 microSD card is available; do not format the card.
- Capture another `udp_probe_timeout` with the current diagnostic image to determine why an intermittent Xiaozhi UDP probe loses its reply. Multi-turn conversation has already worked in user testing.
- Repeat longer and back-to-back Xiaozhi replies to measure playback stack margin and investigate the one observed receive-queue overflow.
- Confirm Wi-Fi `输` glyph rendering and the exact Backspace/Delete/password-entry behavior on both keyboards.
- Define the external machine-control interface and protocol before implementing that integration. Current device control covers Tab5 display brightness through the local UI and Xiaozhi MCP.

## Security note

Wi-Fi credentials are stored in NVS only when the user chooses to remember them. The checked-in defaults do not enable NVS encryption or flash encryption, so remembered credentials are not protected at rest by this project configuration. No Wi-Fi passwords, activation codes, or generated firmware images belong in Git.

## Flash layout and board writes

`partitions.csv` defines the project's intended layout:

| Partition | Size | Purpose |
| --- | ---: | --- |
| NVS | 24 KiB | Device and application settings |
| OTA metadata | 8 KiB | Active OTA slot selection |
| PHY data | 4 KiB | Wi-Fi calibration data |
| `ota_0` | 6 MiB | Application slot 0 |
| `ota_1` | 6 MiB | Application slot 1 |
| `storage` (SPIFFS) | 3.8125 MiB | Small local assets and settings |
| `coredump` | 64 KiB | Reserved for crash diagnostics |

An earlier write left both OTA slots non-bootable. Recovery rebuilt this project and wrote only the P4 application image to `ota_0` at `0x20000`; esptool verified its hash. The recovery write did not include the partition table, NVS, `ota_1`, storage, coredump, or ESP32-C6 firmware. OTA update and rollback behavior is not implemented. The SPIFFS partition is not mounted; large media files are intended for SD storage.

## Latest validation (2026-12-14)

- The last image flashed and checked on the board is the ESP-IDF 6.1.1 diagnostic image, 2,894,592 bytes (`0x2c2b00`), SHA-256 `412CFF4626D618DEBAAB7CCF6614D615F64962740DC692B53F15220F34673EAB`. Esptool wrote and verified only the P4 app at `0x20000`; the partition table, NVS, alternate OTA slot, storage, and ESP32-C6 firmware were preserved. The added `CHAT_UDP_HEALTH` log is diagnostic only and does not change probe behavior.
- The latest local build is newer than the flashed image and has **not** been flashed: app BIN 2,891,440 bytes (`0x2c1eb0`), SHA-256 `F13B09170EE7F7CEBD39996AD986A2ABC4BCAD6F115987ABF65D45837EDCAE40`; ELF 26,873,760 bytes, SHA-256 `598E33DC14D6F5906CF2EAA7505489FFAB536F225D42C8F75E38AD0E551DB08A`. Both are local build outputs and are excluded from Git.
- The UI remains confirmed at 1280×720 landscape with Simplified Chinese. USB media browsing, OGG playback, and full JPEG preview have been confirmed by the user. SD-card behavior remains unverified because no card was inserted.
- A successful Xiaozhi turn confirmed spoken input, server response, incoming Opus decode, and audible speaker playback. Serial logs show 64 playback frames with zero decode or write errors. The 12 KiB internal playback stack had 2,136 bytes high-water remaining after decode. The latest test also confirmed TTS-to-auto-listen recovery, successful new capture/Opus send, and UDP RTTs of about 57 ms and 110 ms; no UDP timeout occurred, so the new timeout snapshot has not yet been exercised.
- Wi-Fi scanning previously found 18 APs, and saved credentials connected for the successful Xiaozhi test. The official keyboard and on-screen keyboard are implemented, but exact editing-key behavior and visible rendering of the Wi-Fi `输` glyph still need confirmation.
- The user confirmed MCP brightness control and automatic continuous conversation across multiple turns; serial logs recorded two MCP tool calls. External machine-control protocol is still unspecified. See [`docs/BUILD_ENVIRONMENT.md`](docs/BUILD_ENVIRONMENT.md) for the detailed build, serial, and diagnostic record.

### Xiaozhi follow-up (2026-12-14)

- Earlier listening attempts crashed due to task stack exhaustion. Capture now uses a 32 KiB PSRAM stack; playback uses a 12 KiB internal stack. The current image completed a full response without rebooting, resolving the immediate crash and playback failure in tested turns. Automatic multi-turn conversation was later confirmed; extended stress playback remains a reliability check.
- The previous low microphone-level capture is inconclusive because it was not confirmed that the user spoke clearly during that run. Microphone gain stays at 12 dB pending a controlled capture if low recognition or level readings recur.
- The user exercised the MCP brightness setter successfully. The external machine interface/protocol remains unspecified and untested.

## Build

Use ESP-IDF 6.1.1 with the locked component set. On the current Windows development machine, first dot-source [`tools/idf-env.ps1`](tools/idf-env.ps1), then follow [`docs/BUILD_ENVIRONMENT.md`](docs/BUILD_ENVIRONMENT.md) for configure/build commands and environment notes. To regenerate fonts, run `tools/generate_ui_fonts.ps1` with Noto Sans SC available at `%WINDIR%\Fonts\NotoSansSC-VF.ttf` or set `TAB5_FONT_PATH` to the font file.
