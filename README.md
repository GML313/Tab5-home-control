# Tab5 Native HMI

A native ESP-IDF application for the M5Stack Tab5, built on Espressif's Tab5 BSP and LVGL. It is a standalone application rather than a port of the older Brookesia project.

![Tab5 home screen preview](mockups/tab5-home-preview.png)

*Design preview of the home screen: Xiaozhi, Music, Pictures, Device Control, and Settings in the light palette.*

## Platform

- ESP-IDF 6.1.1, target ESP32-P4.
- Hardware validated on chip revision v1.3 and Tab5 board version 3.
- 16 MiB flash and 32 MiB PSRAM at 200 MHz.
- Display and touch: ST7121 / ST712x, 1280 x 720 landscape (LVGL `LV_DISPLAY_ROTATION_90`).
- Wi-Fi: ESP-Hosted 3.1.0 with the ESP32-C6 coprocessor; station mode only.
- Default UI language is Simplified Chinese; English is selectable through the project Kconfig.

## Features

### Home screen and navigation

The home screen uses a light, single-accent palette: a large Xiaozhi card, a wide Music card, a narrower Pictures card, a wide Device Control banner, and a Settings gear in the top bar. The top bar also carries Wi-Fi and battery indicators. Each module opens its own page with a compact back button.

- **Xiaozhi** opens and manages the voice conversation.
- **Music** lists local audio files and provides volume and repeat controls.
- **Pictures** lists local JPEG files.
- **Device Control** contains the Tonybot remote.
- **Settings** contains Wi-Fi setup, display brightness and volume, hardware diagnostics, and the media-upload address.

### Xiaozhi voice assistant

- Opening the Xiaozhi page starts a hands-free conversation; leaving the page disconnects it.
- The Reactivate button acknowledges an already active connection attempt, and it queues a new attempt only when the connection is idle.
- Spoken replies use the Tab5 speaker at the shared volume level. Xiaozhi can change that level by voice through the `self.audio_speaker.set_volume` MCP tool.
- The Xiaozhi transport remains connected while local music controlled by Xiaozhi is playing.
- The native MCP engine exposes the Tab5 tools listed under [Xiaozhi MCP tools](#xiaozhi-mcp-tools).

### Music

- The catalog scans mounted SD and USB-A volumes recursively and asynchronously. Hidden entries and Windows metadata directories are skipped.
- The media catalog is allocated in PSRAM and holds up to 1024 entries. The on-device list shows six rows per page with previous/next controls.
- Supported local formats:
  - **WAV**: RIFF/WAVE PCM, 48 kHz, mono, signed 16-bit.
  - **OGG/Vorbis, Ogg Opus, MP3, FLAC, M4A/AAC, AAC**: decoded through Espressif's simple-decoder path.
- Playback is streamed from the mounted volume. Output is one or two channels and the speaker path is 16-bit PCM.
- The Music page has `-` / `+` volume buttons with a percentage readout; each press changes the output level by 10 percent. The Settings page exposes the same volume control, and Xiaozhi replies use the same level. Volume takes effect during active Music playback.
- `单曲循环` repeats the current track. `列表循环` advances to the next audio file in the current catalog order and wraps after the last file. The active repeat button is highlighted; tapping it again returns to one-shot playback. Repeat modes apply to Music-page playback only, not to tracks requested through Xiaozhi, and a playback error ends repetition instead of retrying.
- Volume and repeat mode are runtime settings: after a reboot, volume returns to 50% and repeat returns to one-shot playback.
- FLAC's 16/24/32-bit decoder output is accepted; 24-bit and 32-bit samples are downconverted to 16-bit before the speaker write. This matches the board's verified 16-bit I2S path and supports high-resolution FLAC, including the 48 kHz, stereo, 24-bit track that was used for validation.
- OGG output and the named 24-bit FLAC have been confirmed on hardware. WAV is implemented but not separately listed here as recently confirmed. Other MP3/FLAC/M4A/AAC files, higher sample rates, and multichannel FLAC still need wider coverage; the player accepts one or two channels.

#### Local music by voice

Opening the Xiaozhi page refreshes the SD/USB music catalog before the chat connects. The voice-facing list is deliberately capped at 32 tracks even though the on-device page can browse the larger catalog.

- `tab5_music_play` queues a track; it starts after the current TTS response releases the shared audio path.
- The normal auto-listen cycle is suppressed while a Xiaozhi-controlled track is pending or playing.
- Tapping **Start Listening** pauses the track, releases the speaker/filesystem mutex, and lets Xiaozhi use the microphone. The track resumes after that spoken turn unless the user requested another track or a stop.
- Leaving the Xiaozhi page stops the Xiaozhi-controlled track. The catalog is not rescanned while the page stays open.

### Pictures

- The Pictures page scans mounted SD and USB-A volumes for baseline JPEG files. The catalog uses the same PSRAM-backed, 1024-entry, six-row paged model as Music.
- JPEG decoding runs in a PSRAM-stack worker using direct VFS stdio. The UI is updated under the display lock after decoding, so large files do not block the LVGL thread.
- The decoded buffer preserves up to a 1280-pixel long edge in either orientation (maximum 1280 x 1280). This avoids pre-shrinking a photo before the full-screen aspect-fill crop.
- Tapping the preview opens a full-screen view; tapping again returns to the preview. A portrait image on the landscape screen is rotated 90 degrees clockwise, while square images are not rotated.
- Newly uploaded pictures are normalized by the browser to at most 1280 pixels on their long edge and re-encoded as baseline JPEG. Existing oversized files still decode at their source resolution, subject to the 1280-pixel decode limit.
- Device-side PNG, WebP, HEIC, and progressive JPEG are not supported. Very wide panoramas can still be upscaled when aspect-filled; full-screen photo sharpness after the latest decode-buffer change still needs a final visual check.

### Wi-Fi media upload

Once the station obtains an IPv4 address, the Tab5 starts an embedded HTTP server on port 80. Settings displays a URL such as `http://192.168.1.20/?t=<token>`. The token is generated per boot, and requests without it are rejected.

The page is embedded in the firmware and works from Android, iOS, and desktop browsers:

- Accepts music files in the local supported formats: `mp3, flac, m4a, aac, ogg, opus, wav`.
- Accepts **JPG/JPEG** pictures only; the browser scales them to a maximum 1280-pixel long edge and converts them to baseline JPEG before upload.
- Writes music to `/sdcard/Music` and pictures to `/sdcard/Pictures`.
- Streams each upload into a hidden temporary file, sanitizes the filename, de-duplicates names, and renames the file after completion.
- Stops active local playback and holds the shared filesystem mutex while writing.
- Limits each file to 128 MiB and keeps a 512 KiB free-space margin.
- Requires the user to press **Scan** on the Music or Pictures page after an upload; there is no automatic catalog refresh yet.

The upload endpoint is plain HTTP on the local network. Keep it on a trusted network and do not expose port 80 to the internet.

### Device control (Tonybot)

The Device Control page is a remote for Tonybot. It auto-probes when opened with Wi-Fi connected and can be probed manually.

- Direction pad: forward `21`, back `22`, turn left `34`, turn right `35`, stop `19`.
- Action presets: wave `9`, bow `10`, push-up `7`, squat `16`, waist twist `50`, street dance `150`, spread wings `17`, left hook `57`, left-foot kick `55`, sit-up `8`, march in place `49`, gymnastics `103`.
- Touch actions are sent asynchronously. The UDP socket is closed after each operation, and the module only sends while Wi-Fi reports connected.

Robot protocol, on UDP port 5005:

- `P` discovers the robot; the reply is `TONYBOT|<robot-ip>`.
- `A<number>` runs action group 0-158 and replies `OK` or `ERR`.

The robot-side program implementing this protocol is not part of this repository. The robot runs one action group at a time, and **stop is queued behind the current action rather than being an immediate emergency stop**. The protocol has no authentication or encryption.

### Settings and keyboards

- Wi-Fi setup with the official 70-key Tab5 keyboard and the LVGL on-screen keyboard. Saved credentials can be stored in NVS.
- Display-brightness slider; the Xiaozhi brightness tool also updates this setting.
- Volume `-` / `+` buttons with a percentage readout, shared with Music playback and Xiaozhi replies.
- One-shot audio and SD-card diagnostic action.
- Current media-upload address when Wi-Fi has an IPv4 address.
- In the top bar, Wi-Fi and INA226 battery status are shown; the battery monitor is initialized during startup.

### Fonts and localization

Chinese text is built into two LVGL subset fonts at 22 px and 28 px. The generator is `tools/generate_ui_fonts.ps1`; it uses Noto Sans SC and emits uncompressed 4 bpp bitmaps for this project's LVGL configuration.

The 28 px face (media lists and the Xiaozhi status line) includes the complete GB2312 repertoire from `tools/font_extra_gb2312.txt`; `CONFIG_LV_FONT_FMT_TXT_LARGE` is enabled for its bitmap. The 22 px face stays on the UI-only subset. Characters outside the selected face's coverage (for example emoji or rare non-GB2312 characters) are displayed as `?`. Font attribution and the OFL license are in `main/fonts/NOTICE.txt` and `main/fonts/OFL.txt`.

## Xiaozhi MCP tools

The native MCP engine registers eight tools:

- `tab5_get_device_status` - Wi-Fi state, display brightness, and speaker volume.
- `tab5_set_display_brightness` - set backlight percentage from 10 to 100.
- `self.audio_speaker.set_volume` - set speaker volume from 0 to 100; the value applies to Xiaozhi replies and local music, and also updates the Settings and Music labels.
- `tab5_robot_action` - run action group 0-158; waits up to 800 ms for `OK`/`ERR`. A missing reply is reported as a long-running action rather than a hard failure.
- `tab5_robot_check_link` - probe the robot and return its IP or a failure reason.
- `tab5_music_list` - list up to 32 local audio files from the Xiaozhi-page scan.
- `tab5_music_play` - resolve a 1-based `index` or file-name `query` and queue playback after the spoken reply.
- `tab5_music_stop` - queue a stop of the Xiaozhi-controlled track.

The MCP engine logs `MCP_ENGINE_READY tools=8` when it starts.

## ESP-Hosted / ESP32-C6 compatibility

The board runs ESP-Hosted 3.1.0 with ESP32-C6 firmware 0.0.0. The older C6 firmware does not advertise its SDIO staging mode, so the host rejects multi-frame reads larger than one 1536-byte frame and HTTPS bootstrap can fail with:

```text
SDIO RX read (2048 bytes) exceeds staging target (1536 bytes)
rx_get_buffer(1687) failed; skipping read
HTTP_BOOTSTRAP_FAILED result=ESP_ERR_HTTP_CONNECT
```

`main/network/sdio_rx_compat.c` wraps `eh_host_bus_sdio_set_rx_staging_target` at link time and restores on-demand receive-buffer growth. The linker options are in `main/CMakeLists.txt`. This workaround can be removed after the C6 firmware is upgraded to a release that reports its SDIO mode (ESP-Hosted 2.12.0 or later; matching host release preferred). Upgrading the C6 firmware is still recommended.

## Current build

The current board image is the 2026-12-20 voice-volume build, which adds the Xiaozhi `self.audio_speaker.set_volume` MCP tool (embedded App version `421a768-dirty`):

- Application size: 5,618,448 bytes (0x55BB10).
- Application SHA-256: `48D9840E1C1EE2E46470A83E14FFFB2F1EFA0C81EEF73359C04DAB7BB35DB6F5`.
- ELF SHA-256: `8C5B9D1E4DE100952D5FEDC56F817B9F8F1A2C1A9B37E27310AE52990A7648BC`.
- App partition free space: 673,008 bytes (0xA44F0, about 10.7%).
- Flashed to COM6 `ota_0` at `0x20000` on 2026-12-20 21:51–21:52 (Asia/Shanghai); `write-flash`, an independent `verify-flash`, and a 20-second boot check passed. The boot log confirms App version `421a768-dirty`, ELF SHA-256 prefix `8c5b9d1e4`, display initialization, `AUDIO_VOLUME percent=50`, and no panic or reboot loop. The keyboard was not detected on this boot (I2C initialization failed); the touch keyboard remains available.
- The user confirmed that this build passed on-device verification on 2026-12-20, including Xiaozhi voice control of the speaker volume. The boot capture did not open a Xiaozhi session, so the captured log contains no MCP invocation lines. Previous hardware confirmations of the named 24-bit FLAC, OGG, upload, catalog paging, and physical keyboard were made on earlier images and do not automatically apply to this build.

Version archive (outside the repository):

- `../artifacts/Tab5-home-control-421a768-voice-volume-20261220/`
- `../artifacts/Tab5-home-control-421a768-voice-volume-20261220.zip`

The archive contains the app image and ELF, bootloader/partition files, build/flash/verify/boot logs, SHA-256 checksums, and the build and flash records.

## Build and flash

Use ESP-IDF 6.1.1 with the locked component set. The repository-local entry point is `build-tab5.ps1`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build-tab5.ps1 -BuildDirectory build_bsp_smoke -Jobs 8
```

The script resolves ESP-IDF and its toolchain through `tools/idf-env.ps1`: explicit `-IdfProfile` / `TAB5_IDF_PROFILE`, an already active `IDF_PATH` and `IDF_PYTHON_ENV_PATH` environment, or EIM's `eim_idf.json` metadata. No drive-specific IDF path is stored in the repository. The script reconfigures automatically when `sdkconfig.defaults` is newer than `sdkconfig`; `-Reconfigure` forces it.

Application-only flash (the usual case) writes `tab5_native_hmi.bin` to `ota_0` at `0x20000` through COM6. Do not rewrite NVS, the ESP32-C6 firmware, or the partition table unless that is specifically intended. Use `verify-flash` after `write-flash`.

Generated fonts are committed. To regenerate them, run `tools/generate_ui_fonts.ps1` with Noto Sans SC installed (or set `TAB5_FONT_PATH`). The generator prefers `npx` and falls back to `pnpm dlx` for `lv_font_conv@1.5.3`; it reads extra 28 px characters from `tools/font_extra_gb2312.txt`. The script is stored as UTF-8 with BOM so Windows PowerShell parses its Chinese literals correctly.

### Flash layout

`partitions.csv` defines the intended layout:

| Partition | Size | Purpose |
| --- | ---: | --- |
| NVS | 24 KiB | Device and application settings |
| OTA metadata | 8 KiB | Active OTA slot selection |
| PHY data | 4 KiB | Wi-Fi calibration data |
| `ota_0` | 6 MiB | Application slot 0 |
| `ota_1` | 6 MiB | Application slot 1 |
| `storage` (SPIFFS) | 3.8125 MiB | Small local assets and settings |
| `coredump` | 64 KiB | Reserved for crash diagnostics |

Development images have only been written to `ota_0`. OTA update and rollback are not implemented, and the SPIFFS partition is not mounted; large media files are intended for SD storage.

## Known limitations and future work

- **Video playback** is not implemented. The ESP32-P4's decoder limits, display-path constraints, and possible prepared-file options are recorded in [VIDEO_FEASIBILITY.md](docs/VIDEO_FEASIBILITY.md). The current focus is audio and pictures.
- **Robot vision** is a plan only, not implemented. The proposed ESP32 camera -> Orin Nano -> TonyBot pipeline is recorded in [ROBOT_VISION_PLAN.md](docs/ROBOT_VISION_PLAN.md).
- **Audio coverage**: WAV is limited to 48 kHz mono 16-bit; compressed formats accept one or two channels. High sample rates, multichannel FLAC, and unusual M4A container layouts remain to be tested.
- **Volume and repeat controls**: volume and repeat mode are runtime settings and are not persisted across reboots.
- **Pictures**: baseline JPEG only; extreme-aspect images and images smaller than 1280 pixels on the long edge can still be upscaled. Full-screen sharpness after the latest decode-buffer change needs a final visual confirmation.
- **Upload**: manual Scan is required after uploads; the server is plain HTTP with a convenience token, not TLS or strong authentication. Concurrency with Xiaozhi, large uploads, and low-memory margins need more testing.
- **SD cards**: mount, media scan, upload writes, and catalog paging have been user-confirmed, but hot-swap, full-card, and 1024-entry stress testing remain open. The probe never formats a card.
- **Flash headroom**: the app partition is about 10.7% free. Further font expansion or additional decoders need a size review.
- **ESP32-C6 firmware**: upgrade the coprocessor firmware and then remove the SDIO compatibility shim described above.
- **Robot side**: stop is queued, not preemptive; the UDP protocol has no authentication; multiple-robot selection is not implemented.
- **Validation**: broader MP3/FLAC/M4A/AAC files, long/back-to-back Xiaozhi replies, and final visual checks of the light UI and fullscreen photos remain useful regression coverage.

## Security notes

- Wi-Fi credentials are stored in NVS only when the user chooses to remember them. The checked-in defaults do not enable NVS encryption or flash encryption.
- Do not commit Wi-Fi passwords, activation codes, or generated firmware images.
- The robot UDP protocol is unauthenticated and should stay on a trusted local network.
- The media-upload endpoint is unencrypted HTTP on the station LAN. Its per-boot URL token is a convenience check, not strong authentication; any holder can write files or interrupt playback. Keep port 80 off the internet.
- Uploaded filenames are sanitized, path separators are rejected, and uploads are limited to 128 MiB with a free-space margin.

## Repository layout and documentation

- `main/app_main.c` - application startup, media page state, playback/scan tasks, picture decode jobs, upload-service lifecycle.
- `main/ui/` - LVGL shell, pages, icon masks, and generated Chinese fonts.
- `main/media/` - media scanning, compressed/WAV playback, JPEG preview, and voice-music catalog helpers.
- `main/network/` - ESP-Hosted compatibility, network probing, and the Wi-Fi upload server/page.
- `main/xiaozhi/`, `main/robot/`, `main/audio/`, `main/power/`, `main/storage/` - voice/MCP, Tonybot UDP, audio paths, battery monitoring, and SD/USB storage.
- `build-tab5.ps1`, `tools/` - build entry point, IDF environment resolution, boot-log capture, and font generation.
- [TASK_MEMORY_AUDIT.md](docs/TASK_MEMORY_AUDIT.md) - tasks, stacks, static sections, memory and flash headroom.
- [VIDEO_FEASIBILITY.md](docs/VIDEO_FEASIBILITY.md) - deferred video playback research.
- [ROBOT_VISION_PLAN.md](docs/ROBOT_VISION_PLAN.md) - proposed future robot-vision pipeline (plan only).
- [BUILD_ENVIRONMENT.md](docs/BUILD_ENVIRONMENT.md) - historical build-environment and incident log.
- `main/fonts/NOTICE.txt` and `main/fonts/OFL.txt` - font attribution and license.
