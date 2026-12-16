# Tab5 Native HMI

Native ESP-IDF application for the M5Stack Tab5, built on Espressif's Tab5 BSP and LVGL. This project was started as a clean base rather than adapting the previous Brookesia application.

## Platform

- ESP-IDF 6.1.1.
- `espressif/m5stack_tab5` 1.3.4, pinned by the component manifest and lock file.
- Target: ESP32-P4; tested on chip revision v1.3 and Tab5 board version 3.
- Flash: 16 MiB. PSRAM: 32 MiB at 200 MHz.
- BSP display and touch controller: ST7121 / ST712x.
- UI canvas: 1280 x 720 landscape, using `LV_DISPLAY_ROTATION_90`.
- Default UI language: Simplified Chinese. English is available through the project Kconfig choice.

## Application shell

The home page has five touchable entries: Xiaozhi voice assistant, music, pictures, device control, and settings. Each entry opens its own page with a return button.

- **Xiaozhi**: opening the page starts hands-free conversation; leaving it disconnects. The Reactivate button gives a persistent acknowledgement when a connection attempt is already active, and queues a new attempt only from an inactive state.
- **Device control**: Tonybot robot remote with a direction pad, stop, probe, and 12 action presets. Display brightness has moved out of this page.
- **Settings**: Wi-Fi setup, the display-brightness slider, and the one-shot audio/SD diagnostic action.
- **Music / Pictures**: scan mounted SD and USB-A volumes recursively and asynchronously (hidden entries and Windows metadata folders are skipped; results and the directory queue are bounded). Music lists WAV, OGG, and Opus files with a Play button; Pictures lists baseline JPEG files with a Preview button. Tapping the selected preview image opens it as a full-screen, aspect-filled view that covers the page and status bar; a portrait image on the landscape screen is turned 90° clockwise so its long edge follows the screen's long edge, and tapping again returns to the preview.

Chinese text is built into two LVGL subset fonts at 22 px and 28 px. The font generator is `tools/generate_ui_fonts.ps1`; it uses Noto Sans SC and emits uncompressed 4 bpp bitmaps to match this project's LVGL configuration. The generator includes CJK/full-width characters found in application C/H sources, including the robot labels, the `输` glyph used by Wi-Fi password feedback, and the `定` glyph used by Device Control. The 28 px face (used by media lists and the Xiaozhi status line) additionally includes the complete GB2312 repertoire from `tools/font_extra_gb2312.txt` (6,763 Hanzi plus symbols/kana); `CONFIG_LV_FONT_FMT_TXT_LARGE` is enabled for its bitmap. The 22 px face stays on the UI-only subset to bound flash use. Media filenames are still checked against the selected font; characters outside its coverage (for example emoji or rare non-GB2312 characters) are displayed as `?`. Font attribution and the OFL license are in `main/fonts/NOTICE.txt` and `main/fonts/OFL.txt`.

WAV playback accepts RIFF/WAVE PCM, 48 kHz, mono, signed 16-bit audio. OGG playback uses Espressif's simple decoder with Vorbis and Opus enabled; decoded output must be 16-bit PCM with one or two channels. Playback is streamed from the mounted volume and OGG output has been confirmed on the Tab5. JPEG viewing uses LVGL's Tiny JPEG decoder and the stdio filesystem driver mapped to the mounted VFS; a full JPEG preview from USB has been confirmed. The decode is sized for the 1280 x 720 canvas, so the preview scales it down and the full-screen viewer can show real detail without re-reading the file. The full-screen view uses aspect-fill and crops any overflow; first, an image whose long-edge orientation differs from the screen (a portrait image on the landscape display) is rotated 90° clockwise so its long edge follows the screen's long edge. Square images are not rotated. Tiny JPEG supports baseline JPEG only.

## Recent changes (2026-12-16)

- Pictures now toggle between the selected preview and a full-screen view when the preview image (or the full-screen image) is tapped. The full-screen view matches the image's long edge to the screen's long edge: a portrait image on the landscape screen is rotated 90° clockwise before aspect-fill, while landscape and square images are not rotated. This long-edge alignment build is compiled, flashed to COM6, and boot-verified. The user confirmed on the board that the full-screen long-edge alignment and tap-to-return behavior work.
- Added INA226 battery monitoring and a top-right status overlay for Wi-Fi and battery state; the status task runs from PSRAM.
- Added Xiaozhi voice control for local SD/USB music with `tab5_music_list`, `tab5_music_play`, and `tab5_music_stop`. A playing track pauses when "Start Listening" is tapped and resumes after the spoken turn unless a new track or stop was requested. Leaving the Xiaozhi page stops that Xiaozhi-controlled track.
- Expanded the 28 px UI font to the full GB2312 repertoire and made media-name truncation UTF-8-safe.
- Media browsing now scans SD/USB volumes recursively with bounded traversal.

## Recent changes (2026-12-15)

- Added Tonybot robot control in **Device Control**, backed by a single UDP sender module under `main/robot/`.
- Moved display brightness from Device Control to **Settings**; the existing `tab5_set_display_brightness` MCP tool still updates it.
- Registered two robot MCP tools, `tab5_robot_action` and `tab5_robot_check_link`, in the native Xiaozhi MCP engine.
- Fixed Xiaozhi `ESP_ERR_HTTP_CONNECT` on this board by adding a host-side SDIO staging compatibility layer for the old C6 coprocessor firmware.
- Reduced internal-RAM pressure so the robot feature and Xiaozhi can coexist: shared robot button contexts, short-lived robot helper tasks that close their socket after every operation, and audio capture/playback task stacks in PSRAM.
- Final user validation passed on the final image: full spoken Xiaozhi round trip and TTS playback, voice robot commands, voice brightness changes, and the Device Control robot buttons after the service/memory refactor.

## Robot control (Tonybot over Wi-Fi)

The robot side exposes a small UDP protocol on port 5005:

- `P` discovers the robot; it replies `TONYBOT|<robot-ip>`.
- `A<number>` runs action group 0-158 and replies `OK` or `ERR`.

All robot socket creation, packet construction, probing, and reply handling live in `main/robot/tab5_tonybot_service.c/.h`. Both the touch UI and the Xiaozhi MCP tools call this module; no other file sends robot commands. The robot-side script is not changed by this repository and is expected to implement the protocol above.

### Touch interface

The Device Control page contains:

- Status line and a **probe** button at the top; the page auto-probes when it opens with Wi-Fi connected, and again if Wi-Fi obtains an IP while the page stays open.
- Direction pad: forward `21`, back `22`, turn left `34`, turn right `35`; stop `19`.
- Action presets: wave `9`, bow `10`, push-up `7`, squat `16`, waist twist `50`, street dance `150`, spread wings `17`, left hook `57`, left-foot kick `55`, sit-up `8`, march in place `49`, gymnastics `103`.

Touch actions are sent asynchronously and do not wait for a reply. All helper tasks use PSRAM stacks and short lifetimes; the UDP socket is closed after each operation. The service only sends when Wi-Fi reports connected.

### Xiaozhi MCP tools

The native MCP engine registers seven tools:

- `tab5_get_device_status` — Wi-Fi state and display brightness.
- `tab5_set_display_brightness` — backlight percentage from 10 to 100.
- `tab5_robot_action` — action id 0-158; waits up to 800 ms for `OK`/`ERR`. A missing reply is reported as a long-running action rather than a hard failure.
- `tab5_robot_check_link` — probes the robot and returns its IP or a failure reason.
- `tab5_music_list` — lists up to 32 WAV/OGG/Opus files found by the Xiaozhi-page media scan.
- `tab5_music_play` — resolves a 1-based `index` or file-name `query` and queues playback for the end of the spoken reply.
- `tab5_music_stop` — queues a stop of the Xiaozhi-controlled track.

The robot tool descriptions carry the validated action-group names (walking, body moves, greetings, combat/kicks, dances 150-158). The MCP engine logs `MCP_ENGINE_READY tools=7 transport=...` when it is started.

### Local music by voice

Opening the Xiaozhi page refreshes the SD/USB music catalog before the chat connects. `tab5_music_play` only queues a track; it starts after the current TTS response releases the shared audio path, and the normal auto-listen cycle is suppressed while that track is pending or playing. Tapping **Start Listening** pauses the track, releases the speaker/filesystem mutex, and lets Xiaozhi use the microphone. When that spoken turn's TTS ends, the device resumes the paused track unless the user asked for a different track or a stop. The implementation keeps the xiaozhi transport connected while music plays; exiting the Xiaozhi page stops the Xiaozhi-controlled track. Only WAV/OGG/Opus files are supported, and the catalog is not rescanned while the page stays open.

### Constraints

- The robot runs one action group at a time and only answers after the action finishes. **Stop is queued behind the current action; it is not an immediate emergency stop.** Making it preemptive requires a robot-side firmware change.
- The robot does not answer `P` while it is executing a long action; action buttons do not depend on a successful probe.
- The robot protocol has no authentication or encryption. Keep the Tab5 and robot on a trusted local network.
- Voice control is available only while the Xiaozhi page holds its connection; leaving the page disconnects it. It is not kept alive in the background on the Device Control page.

## Hardware-path and integration status

| Path | Current result |
| --- | --- |
| Display and rotation | Initialized at 1280 x 720 landscape. |
| Touch | Navigation to all five modules and the Device Control controls were confirmed by the user during this development cycle. |
| Audio / Xiaozhi voice | Capture and playback task stacks live in PSRAM. Automatic runs reached `LISTENING` with both stacks external; the user confirmed a full spoken round trip and TTS playback on the final image. |
| SD storage | SDMMC mount and browsing are not yet verified with a microSD card. The probe never formats a card. |
| Network | ESP-Hosted 3.1.0 with C6 firmware 0.0.0. Saved Wi-Fi credentials connect. The host-side SDIO compatibility shim lets HTTPS bootstrap and MQTT complete; upgrading the C6 firmware is still recommended. |
| Keyboard and Wi-Fi setup | The official 70-key Tab5 keyboard and the LVGL on-screen keyboard are implemented and in use. Exact editing-key behavior and the Wi-Fi `输` glyph still deserve a visual check. |
| Music and pictures | Recursive SD/USB scanning, WAV/OGG/Opus playback, and JPEG preview are wired. OGG playback and JPEG preview were user-confirmed. The full-screen picture toggle and its long-edge alignment are implemented, compiled, flashed, and boot-verified; the user confirmed the full-screen long-edge alignment and tap-to-return behavior (2026-12-16). WAV is limited to 48 kHz mono 16-bit PCM; OGG output is limited to 16-bit mono/stereo; JPEG is baseline-only. |
| Display brightness | The Settings slider and the Xiaozhi MCP brightness tool were user-confirmed. MCP changes update the Settings slider. |
| Robot control (touch) | Robot buttons, direction pad, stop, and action presets were confirmed by the user, including after the final service/memory refactor. |
| Xiaozhi MCP | Seven tools initialize and the native transport reaches MQTT and the audio channel. Voice robot commands and voice brightness control were confirmed on an earlier image; the requested local-music and pause/resume flow was user-confirmed on 2026-12-16. |

## Xiaozhi connection fix

`ESP_ERR_HTTP_CONNECT` on this board was reproduced with serial evidence:

```text
SDIO RX read (2048 bytes) exceeds staging target (1536 bytes)
rx_get_buffer(1687) failed; skipping read
HTTP_BOOTSTRAP_FAILED result=ESP_ERR_HTTP_CONNECT
```

ESP-Hosted 3.1.0 sizes its SDIO receive staging buffers once from the coprocessor initialization data. The old C6 firmware on this board (`0.0.0`) does not advertise its SDIO mode and sends multi-frame reads larger than one 1536-byte frame; the host rejects those reads and the TLS handshake stalls. `main/network/sdio_rx_compat.c` wraps `eh_host_bus_sdio_set_rx_staging_target` at link time and skips a one-frame target, restoring on-demand buffer growth. `main/CMakeLists.txt` adds the matching linker flags. This follows the workaround validated on an M5Stack Tab5 in ESPHome's `esp32_hosted` component.

After the fix, HTTPS bootstrap, MCP engine creation (`tools=4`), MQTT connection, and the audio channel reached `LISTENING` in repeated automated runs. The remaining memory headroom was improved by:

- moving robot button contexts out of every page into one shared shell array;
- replacing the robot persistent worker/queue with short-lived PSRAM-stack helpers and per-operation socket close;
- moving both the capture and playback audio task stacks to PSRAM.

The workaround can be removed after the C6 firmware is upgraded to a release that reports its SDIO mode (ESP-Hosted 2.12.0 or later; ideally the matching host release).

## Local build (2026-12-16)

- Current image on the board (picture long-edge alignment): `build_bsp_smoke/tab5_native_hmi.bin`: 5,536,224 bytes, SHA-256 `0A089D2BE8645FAA37A0D21913DF379C648B463E680D85900383FEACBF3803CC`. App partition free space: 755,232 bytes (about 12%). The 28 px GB2312 font bitmap accounts for about 2.42 MB of the image. Compile is clean with no compiler warnings or errors. The application was written to `ota_0` at `0x20000` on COM6 on 2026-12-16 21:47–21:48; the write and read-back verification both matched. A 20-second boot log confirmed the new app (`82c7aa3-dirty`, ELF SHA-256 prefix `cd6f3af3e`), display initialization, `PICTURE_PREVIEW_LAYOUT ... clickable=1`, and `PICTURE_FULLSCREEN_LAYOUT size=1280x720 align=center orientation=long-edge`, with no panic or reset loop. The user confirmed on 2026-12-16 that the full-screen view matches the image's long edge and that tapping again returns to the preview.
- Previous build (first picture full-screen version, superseded): 5,535,728 bytes, SHA-256 `F17F595A7E387626AA25719954322D85C6EC8151DA1DA2F96729FA798714F0CD`. It was written to `ota_0` on COM6, read-back verification matched, and its boot log confirmed the new app and full-screen layout before this long-edge alignment update.
- Earlier validated build (superseded): 5,534,768 bytes, SHA-256 `F3FB8681A58A79CAD1E373D72E07ABC205DCDA35D89C53401C83862653E5A85F`. The user tested the requested voice-music and font behavior on that image and confirmed the requirements were met (2026-12-16).

## Validation (2026-12-15)

- The image flashed for this validation was the final local build of that date: 3,030,784 bytes, SHA-256 `AD9865E21399496D36A375B836199C6C014D736DA34593AB27A48A47ADE12E62`. Only the P4 application was written to `ota_0` at `0x20000`; esptool `verify-flash` matched.
- Boot log confirms `ROBOT_PAGE_LAYOUT actions=12 ...`, `ROBOT_SERVICE_READY target=255.255.255.255:5005`, display initialization at 1280 x 720, and keyboard initialization.
- Automated connection runs (temporary diagnostic build using the same feature code, removed before the final build) reached `BOOTSTRAP_CONFIG`, `MCP_ENGINE_READY tools=4`, MQTT connection, and `SERVICE_STATE state=9` (listening) with capture/playback stacks reported as external.
- User-confirmed on the final image: full spoken Xiaozhi conversation with TTS playback, voice robot commands, voice brightness control, and the Device Control robot buttons after the final service/memory refactor.
- User-confirmed during development: Settings brightness slider, Device Control robot actions, OGG playback, and JPEG preview.
- Detailed historical build and serial records through 2026-12-14 remain in `docs/BUILD_ENVIRONMENT.md`; that document is a running engineering log and predates the robot and voice-compatibility work described here.

## Open work

- Keep the Xiaozhi local-music path covered by regression testing after future audio/session changes (the requested flow was user-confirmed on 2026-12-16). Emoji and characters outside GB2312 are still unsupported.
- Watch application flash headroom after the GB2312 font expansion; if more room is needed, consider compressed LVGL fonts or limiting the extra face to common-character levels.
- Upgrade the ESP32-C6 coprocessor firmware to a release compatible with ESP-Hosted 3.1.0, then remove `main/network/sdio_rx_compat.c` and its linker flags.
- Verify SDMMC mount, media scanning, and file reads when a FAT32 microSD card is available; do not format the card.
- Repeat longer and back-to-back Xiaozhi replies to measure playback queue and stack margins; earlier work noted one receive-queue overflow and an intermittent `udp_probe_timeout`.
- Confirm the Wi-Fi `输` glyph rendering and exact Backspace/Delete/password-entry behavior on both keyboards.
- Robot-side future work: preemptive stop, optional command authentication, and, if multiple robots are used, robot selection.

## Security note

Wi-Fi credentials are stored in NVS only when the user chooses to remember them. The checked-in defaults do not enable NVS encryption or flash encryption, so remembered credentials are not protected at rest by this configuration. No Wi-Fi passwords, activation codes, or generated firmware images belong in Git. The robot UDP protocol is unauthenticated and should remain on a trusted local network.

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

During this development cycle the P4 application was written only to `ota_0` at `0x20000`; the partition table, NVS, `ota_1`, storage, coredump, and ESP32-C6 firmware were not rewritten. OTA update and rollback are not implemented. The SPIFFS partition is not mounted; large media files are intended for SD storage.

## Build

Use ESP-IDF 6.1.1 with the locked component set. The repository-local entry point is `build-tab5.ps1`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build-tab5.ps1 -BuildDirectory build_bsp_smoke -Jobs 8
```

It resolves ESP-IDF and its compiler toolchain through `tools/idf-env.ps1`: explicit `-IdfProfile` / `TAB5_IDF_PROFILE`, an already active `IDF_PATH`+`IDF_PYTHON_ENV_PATH` environment, or EIM's `eim_idf.json` metadata (which points at the generated activation script). EIM does not set user/system-wide Windows environment variables for IDF, so the metadata fallback is the normal path on this workstation. No drive-specific paths are stored in the repository. The script reconfigures automatically when `sdkconfig.defaults` is newer than `sdkconfig`, and otherwise accepts `-Reconfigure` explicitly.

For an interactive shell:

```powershell
Set-ExecutionPolicy -Scope Process ExecutionPolicy Bypass -Force
. .\tools\idf-env.ps1
idf.py -C . -B build_bsp_smoke -DIDF_TARGET=esp32p4 build
```

The detailed environment notes and earlier incident log remain in `docs/BUILD_ENVIRONMENT.md`; they are historical.

Generated font files are committed. To regenerate them, run `tools/generate_ui_fonts.ps1` with Noto Sans SC at `%WINDIR%\Fonts\NotoSansSC-VF.ttf` (or set `TAB5_FONT_PATH`). The generator prefers `npx` and falls back to `pnpm dlx` for `lv_font_conv@1.5.3`; it reads the extra 28 px characters from `tools/font_extra_gb2312.txt`. On this workstation the script is saved as UTF-8 with BOM so Windows PowerShell parses its Chinese literals correctly.
