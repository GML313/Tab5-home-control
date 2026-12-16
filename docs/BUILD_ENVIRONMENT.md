# Windows build environment

> Historical engineering log (last content update before 2026-12-16). It records earlier setup and incident history and contains absolute paths from the original workspace.
> Current build instructions are in the repository README and use the repo-local `build-tab5.ps1`. `tools/idf-env.ps1` now resolves ESP-IDF from the active environment or EIM metadata instead of fixed paths.

This note records the working ESP-IDF setup for the Tab5 development machine.
It applies to this clean native HMI project only.

## Installed versions

- ESP-IDF: `C:\esp\v6.1.1\esp-idf` (6.1.1)
- Python environment: `C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe`
- Ninja: `C:\Espressif\tools\ninja\1.12.1`
- CMake: `C:\Espressif\tools\cmake\4.0.3\bin`
- ESP32-P4 compiler: `C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin`
- Component Manager cache: `C:\cmc`

External component versions are pinned by `dependencies.lock`. Current direct
dependencies include Tab5 BSP 1.3.4, ESP-Hosted 3.1.0, LVGL 9.6.0~1, and USB
MSC Host 1.3.1. Keep all direct external dependencies in
`main/idf_component.yml`; omitting one can make Component Manager remove
managed components that CMake still requires.

## Set up a PowerShell session

Dot-source the helper so its environment changes stay in the current shell:

```powershell
. .\tools\idf-env.ps1
```

This sets the ESP-IDF, Python, Ninja, CMake, compiler, and Component Manager
cache paths, and defines an `idf.py` PowerShell alias that runs the IDF script
with the pinned Python interpreter. It also selects the installed ESP ROM ELF
directory used to generate debugger symbol files. The short cache path avoids a Windows path-length failure while
unpacking the ESP-Hosted 3.1.0 archive. The supported Component Manager setting
is `IDF_COMPONENT_CACHE_PATH`.

The stock `idf.py` lookup currently points at a missing
`C:\Espressif\python_env\idf6.1_py3.13_env`, and the corresponding constraints
file `C:\Espressif\espidf.constraints.v6.1.txt` is also absent. The helper uses
the installed v6.1.1 Python environment and disables only that unavailable
constraints-file check with `IDF_PYTHON_CHECK_CONSTRAINTS=no`.

## Configure and build

```powershell
idf.py -C . -B build_bsp_smoke -DIDF_TARGET=esp32p4 reconfigure
cmake --build build_bsp_smoke --parallel 8
```

Run `reconfigure` after changing a component manifest. It resolves and pins
managed dependencies in `dependencies.lock`. Use the same build directory for
the configure and build commands.

The project is now tracked in Git. A checkout without a commit or usable tag can
still produce a harmless `git describe` warning during configuration.

## Build and dependency incident log

### 2026-12-13: LVGL component download interrupted

The `build_bsp_smoke` reconfigure resolved the first 23 of 25 dependencies,
then failed while fetching `lvgl/lvgl@9.6.0~1` with Windows socket error 10053
(`ConnectionAbortedError`). The Component Manager also suggested checking its
local storage. This happened during dependency preparation, before C/C++
compilation; it is not evidence of a source compile failure. The pinned LVGL
source is present under `managed_components/lvgl__lvgl`, and its version/hash
are recorded in `dependencies.lock`.

Keep Component Manager enabled for this project. The Tab5 BSP declares private
LCD and other dependencies in `idf_component.yml`; disabling Component
Manager and adding package folders through `EXTRA_COMPONENT_DIRS` omits those
manifest-injected dependency edges. The BSP then fails to compile with missing
headers such as `esp_lcd_ili9881c.h`. The helper keeps its old filename for
compatibility, but now uses the normal manifest and lock workflow with the
local component cache:

```powershell
.\tools\idf-offline-build.ps1 -ReconfigureOnly
```

To configure and build in one step, omit `-ReconfigureOnly`. Keep
`main/idf_component.yml` and `dependencies.lock` as the dependency sources of
truth; do not create local-path lock entries from `managed_components`.

The initial reconfigure command also showed that this PowerShell session has no
`idf.py` launcher on `PATH`. `tools/idf-env.ps1` now defines the alias, so the
documented command works after dot-sourcing the helper.

### 2026-12-13: LVGL integrity marker and offline fallback recovery

The installed LVGL source at `managed_components/lvgl__lvgl` matched the locked
SHA-256 (`7d82410747bbfb319531449749e940f440f8414f041f9eaba13f0d1dd7f58cdd`)
when checked with ESP-IDF's `validate_hash_eq_hashdir`, but its generated
`.component_hash` marker was missing after an earlier interrupted download.
The offline fallback also bypassed the Tab5 BSP's manifest dependencies and
produced an invalid local-path lock. A subsequent reconfigure tried to prune
the managed component tree and failed to register `m5stack_tab5`.

Recovery: preserve the invalid lock for diagnosis, remove it from the active
path, and reconfigure with Component Manager enabled from the root manifest.
This restored all 24 managed registry components and the registry-backed lock;
the LVGL integrity marker is present again. The Component Manager used the
configured `C:\cmc` cache and completed without the earlier socket error.
If a marker is missing again, first compare the component tree against the
locked hash, then use the normal Component Manager install path. Do not bypass
manifest processing with `IDF_COMPONENT_MANAGER=0` for this BSP project.

### 2026-12-13: full build and Tab5 boot verified

The normal Component Manager configuration and full build succeeded with
ESP-IDF 6.1.1. The firmware image is `0x170580` bytes, leaving 76% of the
smallest app partition free. The linker emitted LVGL deprecated-API warnings
from `ui/shell.c`; they did not block the image.

The image flashed and booted on COM4 (ESP32-P4 revision v1.3). The board log
reported the rotated UI at 1280x720 and `ui_language=zh-CN`; the USB-A MSC host
service started at `/usb0`. The user confirmed Wi-Fi scanning and USB mounting;
the SD card was absent during this run, and no storage formatting is enabled.

### 2026-12-13: UI font coverage, Wi-Fi keyboard and COM4 monitor

The Chinese UI font sources were present in the build, but their manually
curated symbol list missed characters used by later Wi-Fi and Xiaozhi status
strings. The font generator now adds CJK and full-width characters found in
the current application C/H sources, excluding generated font sources. The
current source set requires 111 such characters; both generated font sizes
contain all of them.

The Wi-Fi password field occupied screen coordinates y=410..458 after display
rotation, while the on-screen keyboard started at y=430 and intercepted most
of the field's touch area. The keyboard now starts below the field. Text areas
also have explicit dark styling and the keyboard is hidden when leaving the
settings page.

USB MSC mount readiness does not guarantee that the media list has matches.
The browser currently scans only the volume root and lists WAV audio or JPG/
JPEG images. Completed scans with zero matches now show an explicit root-folder
empty state; a mounted volume that has not yet been scanned does not claim to
be empty.

The first flash attempt failed because the earlier IDF monitor's nested Python
processes remained alive after its command session exited and retained COM4.
Stopping only that monitor process tree released the port; the retry flashed
successfully and booted with the 1280x720 Chinese UI and USB mounted at `/usb0`.
The resulting app image is `0x175820` bytes with 76% of the smallest app
partition free.

### 2026-12-13: OGG/Opus media path and picture-row selection

The initial OGG integration build reached `main/media/media_service.c` and
failed because `esp_codec_dev_open()` takes a mutable sample-info pointer. The
local sample-info value was made non-const; the incremental build then
completed. The resulting image is `0x20d390` bytes, leaving 66% of the smallest
app partition free. SHA-256:
`B0AB9FFF553AC1784D1A1EC9C4386F4345576FC7A43C3CA77ED33F2A5E76D237`.

This configuration had both LVGL examples and demos enabled by their upstream
defaults, producing 2,253 build steps even though the HMI uses neither. The
project defaults now turn both off for fresh configurations. The existing
generated `sdkconfig` used for this firmware still had them enabled; a clean
configure will use the lean settings. Explicit defaults also enable the OGG
container, Vorbis, and Opus decoders.

The application was flashed with esptool only at `0x20000`, preserving the
partition table, NVS, OTA metadata, and ESP32-C6 firmware. Hash verification
passed. Serial startup confirmed P4 revision v1.3, the existing partition map,
1280x720 landscape display, Chinese UI, and the USB-A host service at `/usb0`.
Subsequent serial logs confirmed a FAT drive mounted at `/usb0`; Music and
Pictures scans each completed with two supported root entries. The SD probe
still times out because no card is inserted. Preview rendering and OGG audio
output are still awaiting user confirmation.

### 2026-12-13: visible media actions

The first OGG-enabled UI listed files but used implicit row taps. The user
confirmed the OGG file was recognized and asked where the playback/preview
button was. Media rows now include explicit localized `播放` and `预览`
buttons, with selection callbacks on the button targets. The Chinese font
subset was regenerated so the new label glyphs are present.

The incremental build completed with an app image of `0x20d610` bytes (66%
free in the smallest app slot). SHA-256:
`3EF661C8887FDC2FB81B034E8A91D583F48083B00C0AFCB5CE628F20810CC6B6`. The
image was written only to `0x20000`; esptool verified it and serial startup
again confirmed the 1280x720 Chinese UI and USB-A host. The user still needs to
confirm that the visible buttons display and that preview/playback work.

### 2026-12-13: media-action reflash and monitor environment

After the user reported that the media action buttons were not visible, the
current binary hash was checked against the explicit-button build above and
matched exactly. To eliminate any uncertainty about the board's active image,
the same binary was flashed again to the P4 app partition at `0x20000` only.
Esptool identified the board as ESP32-P4 v1.3, verified the written data, and
hard-reset it. The serial boot log then confirmed the app loaded from `0x20000`,
the Chinese 1280x720 UI started, and the USB volume mounted at `/usb0`.

In a plain PowerShell session, invoking `idf.py -B build_bsp_smoke -p COM4
monitor` failed because IDF resolved its Python environment to the missing
`%USERPROFILE%\.espressif\python_env\idf6.1_py3.13_env\Scripts\python.exe`.
It also warned that the console was not configured for Unicode. The installed
Python at `C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe` can run
`C:\esp\v6.1.1\esp-idf\tools\idf_monitor.py` directly with
`PYTHONUTF8=1`; this attached successfully and captured the boot log. The
RISC-V `addr2line` utility was not on PATH, so monitor backtrace symbolication
printed a missing-tool warning; normal serial output and the firmware boot were
unaffected. The installed utility is at
`C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin\riscv32-esp-elf-addr2line.exe`.
For direct monitor sessions, add its directory to PATH before running
`idf_monitor.py`; alternatively, use an initialized ESP-IDF shell.

The user is checking for the per-row `播放` and `预览` buttons after this
reflash. Preview rendering and OGG audio output remain unverified on the board.

### 2026-12-13: media-row width diagnosis and corrected layout

The user still could not see the media actions. Serial logs showed the scan
found two files on each page, but music row construction read the hidden LVGL
list width as zero and placed its button at x=-148. This explained the missing
music action. Picture rows had a fixed list width, but their original dark
outline action style was difficult to distinguish.

Media actions were changed to 124x46 high-contrast filled buttons. Page setup
now receives explicit body dimensions, stores the media-list dimensions, and
uses the stored width for row/button coordinates. When opening a module, the
UI explicitly updates layout after unhiding the view. The runtime logs include
configured and resolved list geometry and each action button's coordinates.

The resulting image is `0x20d800` bytes with SHA-256
`7A85F960D5808CEF196319BFF3DD1EB08FAE81958A38E3D56E04E3AB9AFF7FD5`. It was
written only to P4 app offset `0x20000`; esptool verified it and reset the board.
Serial startup confirmed the new app image and USB mount. At startup, while the
music page is hidden, LVGL still reports its resolved geometry as zero; row
creation now uses the configured `1136x252` size and page activation requests a
layout update. The user must confirm the buttons are now visible; playback and
preview remain unverified.

Two `HP_SYS_HP_WDT_RESET` resets were observed during extended browsing and
repeated SD-card probes on the prior firmware. The card was absent, and these
logs do not establish whether the resets were caused by the probes. Recheck
runtime stability after the media-row verification.

### 2026-12-13: official Tab5 70-key keyboard

The user identified the keyboard as the M5Stack Tab5 Keyboard, SKU A164. It
connects to Ext.Port1 over I2C (address `0x6D`, SDA GPIO0, SCL GPIO1, IRQ GPIO50),
so the temporary USB HID input path was removed. USB-A mass-storage support is
still enabled. The Tab5 BSP uses I2C controller 1 on GPIO31/32; the keyboard
therefore uses controller 0 on the Ext.Port1 pins to avoid reconfiguring the
BSP bus.

The official `m5_tab5_keyboard_component` from
[M5Tab5-Keyboard-UserDemo](https://github.com/m5stack/M5Tab5-Keyboard-UserDemo)
is vendored under `components/` from upstream commit
`b4c36227e2f3373e4e1f8cd7063aefa05cbf72bf` (2026-10-29). The app transfers HID
key events to the LVGL task through a FreeRTOS queue and maps standard key usages
to ASCII, including shifted symbols, backspace, delete, tab, and enter. Enter
advances from SSID to password and submits a password from the password field.
Input goes only to the active SSID or password field. The on-screen keyboard is
placed on LVGL's top layer so display rotation does not offset it outside the
screen; physical input hides it. The password field intentionally masks
characters and reports only the character count. The driver log level is WARN
because its INFO events may include typed input.

The first reconfigure after adding the component also pruned the no-longer-used
`espressif__usb_host_hid` dependency while retaining `usb_host_msc`. The first
build found that LVGL 9.6 names the deletion API `lv_textarea_delete_char`; after
correcting it, the full build succeeded. Image size is `0x217b60` bytes, leaving
65% of the smallest app partition free. SHA-256:
`27BF78289CB442D574EB0314A352AB0808CBE6921250CAD568228E8CEDF0D0BD`.

The first image proved that keyboard events reached the application, but
string-mode events sometimes inserted several characters per key and did not
expose editing keys in a useful form. The user also found that the software
keyboard was not visible. The updated image uses HID usages and places the
software keyboard on the LVGL top layer. The HID build image is `0x217da0` bytes,
with 65% of the smallest app partition free. SHA-256:
`4C943058AD0F0CE4DDF4DA2F7470115262709061109F8BFBA3345495E1D9268A`.

The updated image was flashed to COM4 at P4 app offset `0x20000` only; esptool
verified the full write and the existing partition table and C6 firmware were
not rewritten. Serial startup confirmed the existing partition map, landscape
1280x720 Chinese UI, USB MSC mount at `/usb0`, and successful keyboard startup on
I2C controller 0. GPIO ISR service reported `already installed` before the
keyboard-ready message; the official driver accepts this existing service and
completed initialization. The latest on-device check of HID editing keys and
the software keyboard's visible position is pending.

When exiting `idf_monitor.py`, the wrapper can leave nested Python monitor
processes alive and keep COM4 open. If esptool reports the port busy, inspect
the complete `idf_monitor.py` process tree and stop only those monitor
processes before retrying the app-only flash.

### 2026-12-13: Wi-Fi keyboard status glyph and HID diagnostics

The Wi-Fi password feedback string already used `输`, but the committed
generated font subset did not contain U+8F93. Running
`tools/generate_ui_fonts.ps1` from the native project regenerated both font
sizes from current C/H source characters; a cmap check confirmed the glyph in
the 22 px subset. The firmware built successfully at `0x218b90` bytes (65% of
the smallest app partition remains free), SHA-256
`646683C698A6C5F99E83B3D755C5CB7D7F77F714DC4B28BA66E5659C2420FBBF`.

The new image was written only to COM4 P4 app offset `0x20000`. Esptool
verified the full write. Serial startup confirmed the original partition
table, landscape 1280x720 Chinese UI, USB mount, and official keyboard startup.
Physical key behavior is still awaiting user confirmation. Password editing
logs report only action categories and length; they never log key values or
password text. A Delete key at the end of a field now removes the preceding
character, while Delete at an interior cursor remains forward-delete.

One manual flash attempt used plain `python -m esptool`, which resolved to the
machine's Python 3.13 ARM64 install and failed with `No module named esptool`.
After dot-sourcing `tools/idf-env.ps1`, use its pinned interpreter explicitly:

```powershell
& $env:PYTHON -m esptool --chip esp32p4 --port COM4 --baud 921600 write-flash 0x20000 build_bsp_smoke\tab5_native_hmi.bin
```

The retry succeeded. This is a command-selection issue, not a build or
firmware failure.

### 2026-12-13: runtime font probe and Wi-Fi keyboard diagnostics

The HID key handler already handled Backspace (`0x2A`), Delete (`0x4C`), and
Enter (`0x28`). The latest image adds keypad Enter (`0x58`), reports password
length in Unicode characters while retaining byte length in a value-free log,
and logs unmapped actions without logging key values. A startup probe checks
U+8F93 (`输`) against both generated font sizes; a missing-glyph fallback log
reports only that codepoint.

The incremental build completed at `0x218dd0` bytes, leaving 65% of the
smallest app partition free. SHA-256:
`1396B3B9A0F1D1FA53574687C31C469415CF98D67057A61173E4ED0D57F17F5E`. The
image was written only to the COM4 P4 app partition at `0x20000`; esptool
verified the write. After a P4 reset, serial startup confirmed the existing
partition table, 1280x720 Chinese UI, USB mount, and keyboard initialization.
The runtime font probe returned `size22=1 size28=1`. User confirmation of the
physical key actions and rendered `输` remains pending.

### 2026-12-13: first A164 key-editing and glyph retest

The user reports that number keys enter text, but Delete and Enter do not behave
as expected, deletion is not visible, and the displayed password length grows
by three per attempt. They also report that `输` is still missing from the
status text. Source inspection confirms that the password counter counts UTF-8
characters; the HID route recognizes Backspace (`0x2A`), Delete (`0x4C`), main
Enter (`0x28`), and keypad Enter (`0x58`). The generated 22 px and 28 px font
sources both contain a non-empty U+8F93 glyph, and their runtime descriptor
probe returned present. This points to a remaining runtime input/rendering
issue rather than a missing source glyph; exact event routing still needs a
fresh serial trace.

A fresh COM4 monitor is attached without resetting the board using the ESP-IDF
6.1.1 virtual environment's Python. The firmware logs key action categories
and password length only; it does not log key usages or password contents.
The monitor was stopped before the next app-only flash because the nested
`esp_idf_monitor` processes can keep COM4 open.

### 2026-12-13: A164 repeated-key handling and glyph inspection

The HID input adapter previously began accepting same-key reports again after
500 ms and then every 90 ms. The user reported one physical input increasing
the password count by three and Backspace/Delete behaving unexpectedly. The
adapter now suppresses a repeated same-key report until it receives the empty
key report; serial diagnostics show only press/release/repeat categories and
never key usages or text. On-device verification of release behavior, Backspace,
Delete, Enter, and visible glyph rendering is pending.

Font inspection confirmed U+8F93 (`输`) is present in both generated font
subsets and the sparse cmap. The 22 px glyph has a 21x21 bitmap with nonzero
pixel data; the 28 px glyph has a 26x27 bitmap with nonzero pixel data. The
firmware's startup descriptor probe also returns present for both sizes. This
rules out a missing source glyph; visual rendering still needs on-device
confirmation.

The first incremental rebuild failed because `tab5_keyboard_input.cpp` included
`freertos/task.h` before FreeRTOS's base header, producing cascading missing
`TickType_t`/`BaseType_t` declarations when the file was recompiled. The file no
longer uses task APIs, so its redundant task header was removed; the official
keyboard component header supplies the properly ordered FreeRTOS includes.
The build then succeeded. The image is `0x218f40` bytes (65% of the smallest app
partition free), SHA-256:
`5186243E15D33C0AEF67244BD4E9E5239880B13E23B240B8F86AB3BB90C3270E`.

The image was written and verified at COM4 P4 app offset `0x20000` only. The
existing partition table, NVS, alternate OTA slot, and C6 firmware were not
written.

### 2026-12-13: native Xiaozhi/MCP service wiring

The native voice page now starts the existing STA service without triggering
an AP scan, and its Connect/Disconnect controls queue asynchronous Xiaozhi
work. The local MCP engine registers two tools: read Wi-Fi state plus display
brightness, and set display brightness from 10–100%. No SSID or Wi-Fi
credential is exposed through MCP. Audio streaming is still not connected;
the UI reports that limitation. The machine-control protocol is still TBD.

The first build failed at `esp_mcp_property_create_with_int_and_range`: the
locked MCP C SDK 2.2.0 signature requires `(name, default, min, max)`. The
brightness tool now supplies the current backlight level as its default. The
first CMake reconfiguration took 71.2 seconds while resolving the current
ESP-IDF 6.1.1 component graph; this was slow but completed normally. The next
incremental build completed successfully. The candidate image is 0x29f300
bytes, leaving 56% of the 0x600000-byte app partition free. SHA-256:
`F77FB7350610AA458C0B4490E142A7CBD8F7AEF7728FD030EFA574B3BBE8A875`.

The font generator completed successfully after scanning the new Chinese UI
strings. `npx` printed a non-fatal `NODE_TLS_REJECT_UNAUTHORIZED=0` warning;
both font sources were generated and compiled. The candidate was flashed and
verified only at COM4 P4 app offset `0x20000`. Boot logs confirmed the existing
partition table, 1280x720 `zh-CN` UI, U+8F93 (`输`) present in both runtime font
descriptors, official keyboard ready on Ext.Port1, and FAT USB mounted at
`/usb0`. These checks confirm glyph availability, not yet its visible rendering.
The user's physical Backspace/Delete/Enter behavior and visible `输` rendering
are still awaiting confirmation. Xiaozhi network bootstrap and MCP calls have
not yet been exercised on-device.

### 2026-12-13: clean COM4 keyboard/font verification

The generated font CMap was checked directly. For both sizes, the sparse map
starts at U+00B7 and stores U+8F93 (`输`) at relative offset `0x8EDC`, CMap
index 150, glyph ID 246. Its descriptor points to a non-empty 21x21 bitmap in
the 22 px font and a non-empty 26x27 bitmap in the 28 px font. Both font sources
are registered in `main/CMakeLists.txt`.

The candidate app image SHA-256 is
`F77FB7350610AA458C0B4490E142A7CBD8F7AEF7728FD030EFA574B3BBE8A875`; the
running ELF hash reported at boot (`b03b83643...`) matches the local ELF. Boot
also reported the runtime glyph descriptor probe as present for both sizes.
This rules out a missing font asset or stale app image. Actual visible glyph
rendering still needs confirmation on the display.

COM4 had several nested ESP-IDF monitor processes from the native project.
They were stopped and replaced with one monitor, which is currently attached.
The keyboard route logs only action categories and password lengths. Its
current HID branches handle Backspace (`0x2A`), Delete (`0x4C`), main/keypad
Enter (`0x28`/`0x58`); Enter moves from SSID to password or submits from the
password field. No new key-action log has been captured yet, so on-device
verification of the reported editing behavior remains pending.

### 2026-12-13: password feedback glyph and clean COM4 trace

Reattached one direct ESP-IDF monitor after finding two orphaned child
`esp_idf_monitor` processes still holding COM4. The clean monitor opened COM4
and captured a fresh boot; opening the port reset the board via
`CHIP_USB_UART_RESET`. The running ELF hash prefix (`b03b83643...`) matches the
local image, and startup again reported `size22=1 size28=1` for U+8F93.

The image binary contains the exact Wi-Fi feedback literal `已输入密码` and
both `U+8F93` font entries. The 22 px descriptor maps glyph 246 to a 21x21,
4-bpp bitmap; decoding that bitmap produces the expected `输` shape. The 28 px
font also has a non-empty mapped bitmap. Both generated font assets and the
status literal are present in the running image. The remaining check is whether the display paints the glyph on this
status label.

The user reports that digits enter, editing keys behave incorrectly, and the
displayed count rises by three per attempt. It is not yet clear whether one
physical press adds three characters or three entered digits increase the
count by three. The clean monitor is ready to capture key press/release
categories, edit action categories, and password lengths without recording
key codes or text. A temporary-character retest is pending.

### 2026-12-13: latest native image and official-keyboard retest

The latest `build_bsp_smoke` image includes Xiaozhi Opus capture/playback and UI
actions. It is `0x2bfda0` bytes, leaves 54% of the smallest app partition free,
and has SHA-256
`38EDE215603FB968DBDD7FD6783F2A05C38A758718217DA0849C959BB8CDAECC`. It was
flashed to the P4 app partition at `0x20000` only; the partition table, NVS,
OTA backup slot, storage, and C6 firmware were left untouched. Boot reported
1280x720 landscape, Chinese UI, USB storage, and the official Ext.Port1
keyboard. The runtime font descriptor probe returned `size22=1 size28=1` for
U+8F93 (`输`). Xiaozhi network/audio behavior has not been verified on-device.

The user then confirmed numeric input works, but Delete/Enter behavior seems
wrong and the password count increases by three per attempt. The wording does
not yet establish whether one key press adds three characters or three typed
characters add three total. The user also reports that `输` is not visible.
The 22 px and 28 px source subsets both contain U+8F93 with non-empty bitmaps;
the 22 px settings status label uses the 22 px subset, and its runtime lookup
succeeds. This points away from a missing font asset. The visible rendering
symptom still needs to be correlated with the exact status text and current
COM4 action logs.

Physical keyboard action logs report only semantic categories and password
lengths; they do not include key usages, typed characters, or password values.
Use those logs to distinguish `backspace`/`delete_*`/`enter_to_password` from
`append` or `unmapped` on the next controlled retest. Do not use a real Wi-Fi
password for this check.

The current build artifact was rechecked locally: `build_bsp_smoke/tab5_native_hmi.bin`
is 2,882,976 bytes and matches the SHA-256 above. The separate
`tab5_native_hmi_flashed.bin` is a stale 1,529,888-byte artifact
(SHA-256 `95A9F31B58E65DF0FADD5B82B8D08B2E492C339778D40D934C7028FAD493E758`);
no current tool or flash command references it. Flash only
`tab5_native_hmi.bin` for this build.

### 2026-12-13: fresh COM4 runtime identity

Reopened one ESP-IDF monitor on COM4; opening it reset the running app but wrote
no flash. The boot log confirms the active app partition at `0x20000`, project
`tab5_native_hmi`, landscape 1280x720 Chinese UI, USB FAT mount at `/usb0`, and
the official Ext.Port1 keyboard. The live ELF hash prefix `5182a5cd3...`
matches the local ELF SHA-256 `5182A5CD3776A4FEEE48690359C0F10129391D044B8B2E70DAC372C6980BC8A9`. The font probe again reported U+8F93 present at both sizes. A
single COM4 monitor is attached for the next controlled key-action trace.

### 2026-12-13: official HID press/release semantics cross-check

The M5Stack Tab5 Keyboard User Manual states that ordinary HID keys produce
press and release events; release is represented by key code `0`, while the
empty I2C event queue returns `0xFF`. The current adapter returns immediately
on code `0`, suppresses repeated held-key reports, and forwards only press
usages. The application independently filters releases before queueing LVGL
work. Therefore release events are not counted as typed characters. The source
maps Backspace `0x2A`, forward Delete `0x4C`, and Enter `0x28`/keypad Enter
`0x58`; runtime action logs are needed to determine which action the physical
key produced. No action log has arrived from the latest clean boot yet.

### 2026-12-13: Wi-Fi keyboard geometry and Xiaozhi connection diagnostics

The user reports that the on-screen password keyboard is still invisible and
Xiaozhi bootstrap still ends in `ESP_ERR_HTTP_CONNECT`. Existing serial output
shows the HTTP client failing before it receives an HTTP response. The prior
keyboard placement changes (display top layer and settings-page child) have
both failed, so the next image records requested and resolved LVGL position,
hidden flags, parent scroll, display rotation, and logical resolution when the
keyboard opens.

The Xiaozhi connect path now records a DNS lookup and a bounded TCP connection
check to the configured bootstrap endpoint before invoking the existing HTTPS
bootstrap. These diagnostics log only the resolver result, address count, port,
and failure stage/code; they do not log the Wi-Fi SSID, station IP, or
credentials. Certificate verification remains enabled. The physical-keyboard
handler continues to log semantic actions and password lengths only.

Build command: `. .\tools\idf-env.ps1; idf.py -B build_bsp_smoke build`.
The app image is `0x2c08f0` bytes, with 54% of the smallest app partition free,
and SHA-256
`DFAA8B5EA9668A63DFA8C2D374ADDEF829FAE11F01C9D5913FC9A8BD57578AB7`. It was
written only to the P4 app partition at `0x20000`; esptool verified the data
hash, and boot confirmed that the app loaded from `0x20000` with the existing
partition table. Runtime keyboard and Xiaozhi preflight results are pending.

### 2026-12-13: Xiaozhi TLS timeout traced to SDIO DMA heap pressure

A fresh user-triggered connection reproduced the failure with Wi-Fi connected,
valid system time, DNS resolution, and TCP port 443 all confirmed. During the
HTTPS attempt, ESP-Hosted reported TX and RX DMA-buffer OOM, then failed to
allocate a 3584-byte SDIO read buffer before `esp-tls` timed out. The active
configuration had `CONFIG_EH_HOST_PORT_DMA_PREFER_SPIRAM` disabled, so SDIO
frames and streaming staging buffers consumed internal DMA memory despite the
Tab5 having external PSRAM.

The host SDIO frame allocator now uses `eh_host_port_dma_alloc_aligned()` when
DMA-PSRAM preference is enabled. It rounds to the required cache-line boundary;
the allocator tries DMA-capable PSRAM first and falls back to internal DMA RAM.
The project enables `CONFIG_EH_HOST_PORT_DMA_PREFER_SPIRAM` in both
`sdkconfig.defaults` and the active `sdkconfig`. TX and RX use the same aligned
allocation path. ESP-Hosted's fixed mempool remains disabled.

Build: `. .\tools\idf-env.ps1; idf.py -B build_bsp_smoke build` using ESP-IDF
6.1.1. The app image is 2,886,112 bytes (`0x2c09e0`), SHA-256
`AD5C96CE1B818159DDC3516D3BF59E8335EC2A7CE6035C7AEEF08AC3818FF839`, with
54% of the smallest app partition free. Esptool wrote and verified only the P4
application at `0x20000`; boot confirmed that offset and the existing partition
table. Landscape 1280x720 Chinese UI, font probes, USB host startup, and official
keyboard startup all appeared in the boot log.

On the first post-flash Xiaozhi attempt, Wi-Fi, DNS, and TCP 443 passed again;
the previous SDIO TX/RX OOM and TLS timeout did not recur. The service advanced
through HTTP bootstrap into `ACTIVATION_PENDING` (`SERVICE_STATE state=4`), and
the user confirmed that the activation prompt/code is visible. This verifies
that HTTPS bootstrap now reaches the server. Device activation and the
subsequent chat/MCP/audio session still need an on-device check. No activation
code or Wi-Fi credentials are recorded.

The first build after the config change was interrupted while CMake/Ninja still
had a child process running; starting a second build then caused an archive
remove error in `tf-psa-crypto`. The remaining build process was stopped and one
clean incremental build succeeded. Before another build or COM4 flash, confirm
there is only one active ESP-IDF build/monitor process.

### 2026-12-13: Xiaozhi activation handoff

The pinned `esp_xiaozhi` component maps HTTP 202 from `/activate` to
`ESP_ERR_TIMEOUT` and documents that retry policy belongs to the application.
The current service publishes the activation code, frees the bootstrap result,
and returns from its worker command. It does not poll automatically. After
submitting the device code in the Xiaozhi console, the user must press Connect
again on Tab5 to bootstrap and continue activation. This should be made clear in
the on-device activation guidance.

The live COM4 monitor later emitted `SERVICE_STATE state=13 detail_len=40`
twice; enum value 13 is `TAB5_XIAOZHI_STATE_FAILED`. State logging intentionally
omits detail text, so the failure cause is not established from the serial
output alone. The current device status and activation result still need
confirmation. No activation code, Wi-Fi name, or credential was recorded.

### 2026-12-14: Xiaozhi retry returns ESP_ERR_INVALID_STATE

After activation, the user reports that another Connect attempt shows
`ESP_ERR_INVALID_STATE` and “小智已断开”. The old COM4 monitor session had
left six nested `idf_monitor` processes, and its captured output contained no
fresh Xiaozhi trace. Those six monitors were stopped before starting one new
build/flash cycle. A separate idle compiler from an interrupted
`build_bsp_smoke` operation had no parent process and was stopped; no source or
artifact from the old project was used.

Source inspection found a restart-state mismatch. On a transport disconnect,
the service cleared `s_chat_started`, while the pinned `esp_xiaozhi` chat
object kept its internal `started` flag and transport handle. The next Connect
called `esp_xiaozhi_chat_start()` directly; that API rejects a handle whose
runtime/transport has not been stopped with `ESP_ERR_INVALID_STATE`. The
service now retains the runtime-started flag across transport disconnects. A
user retry in `DISCONNECTED` or `FAILED` state aborts/release audio, stops the
old chat transport, and then starts it again. Late audio-channel-close events
only cause a failure when the local audio channel had actually been ready.
Diagnostic logs report the error name and transport restart stages without
logging Wi-Fi or activation credentials.

The rebuilt firmware still needs a clean COM4 retest to confirm this recovers
the service and to determine whether the earlier TLS/AES DMA allocation error
also remains after MQTT transport restart. No activation code or Wi-Fi
credentials are recorded.

The new image built successfully with ESP-IDF 6.1.1. It is 2,887,008 bytes
(`0x2c0d60`), SHA-256
`7830222EB451F472ECCCCC63AAFE0DD5565517E6E23A2082707921F9EF0F21DC`, with
54% of the smallest app partition free. The first app-only flash attempt
stopped before writing: COM4 remained in the Windows serial registry map, but
Windows reported no present serial device, and esptool could not open the
port. No flash data was written.

After the user reconnected COM4, the image was written only at `0x20000` and
esptool verified the data hash. A direct single-process monitor confirmed boot
from the existing `ota_0` partition and the expected image ELF hash. Wi-Fi
connected and obtained an IP; bootstrap DNS/TCP to port 443 passed. MQTT then
repeatedly failed during TLS with `mbedtls_ssl_handshake returned -0x0050`;
IDF 6.1.1 maps this to `MBEDTLS_ERR_NET_CONN_RESET` (“Connection was reset by
peer”). The chat event reports `ESP_FAIL` from the transport, then reaches
`DISCONNECTED`.

The user-triggered retry logged `CHAT_RESTART cleanup previous transport
state=12`, then entered `CONNECTING` before the same peer reset. This verifies
the prior `ESP_ERR_INVALID_STATE` restart bug is fixed on the board; the
remaining failure is the broker closing/resetting the TLS connection. No AES
DMA allocation errors appeared in this trace. The boot preflight showed an
invalid clock (`epoch=707`). The pinned Xiaozhi component has
`CONFIG_XIAOZHI_SYNC_SYSTEM_TIME_FROM_SERVER=y`; the next build logs whether
the HTTPS bootstrap supplied server time and the resulting clock, plus the
MQTT endpoint host/port/transport and whether WebSocket config was offered.
Those logs omit client ID, username, password, SSID, and activation values.

### 2026-12-14: Reserve I2S DMA before network startup

After Xiaozhi connected and MCP initialization completed, tapping “Start
Listening” caused an I2S DMA allocation failure (`ESP_ERR_NO_MEM`) and reboot.
The Tab5 BSP defaults `CONFIG_BSP_ERROR_CHECK=y`; its speaker initializer calls
`bsp_audio_init()` through `ESP_ERROR_CHECK`, converting a recoverable memory
error into a panic. The project now sets `CONFIG_BSP_ERROR_CHECK=n` so BSP
initialization errors can return to the application, and calls
`bsp_audio_init(NULL)` at the beginning of `app_main()`, before display, USB,
and Wi-Fi setup. Startup logs report internal DMA heap free and largest-block
sizes around this reservation.

The first build used ESP-IDF 6.1.1 and completed successfully. Its app image
was 2,885,072 bytes (`0x2c05d0`), SHA-256
`F0DFD63EDA2703260C3504873A61574B37C8008942B2CFE2317D5C0B86D19FDF`, with
54% of the smallest app partition free. Esptool 5.7.0 rejected the unsupported
`--verify` option; rerunning without it wrote only the P4 app partition at
`0x20000` and reported “Hash of data verified.” Boot confirmed the app loaded
from `0x20000`, `EARLY_I2S_READY`, internal DMA free memory of 366,251 bytes
before I2S and 358,463 bytes after it, plus the 1280x720 Chinese UI and normal
USB/keyboard startup.

After that boot, the device joined Wi-Fi and obtained an IP address; the
HTTPS bootstrap completed and provided MQTT configuration. During a later
retry, MCP reported two tools ready and the MQTT session briefly connected,
but TLS receive then failed with `esp-aes: Failed to allocate memory for start
alignment buffer`, followed by `Generating input DMA descriptors failed` and
TLS read error `-0x0084`. The chat protocol canceled its pending `hello`, which
surfaced as `ESP_ERR_INVALID_STATE (hello)`; that is a downstream symptom of
the TLS/DMA failure. From the development PC, DNS resolved the broker host and
TCP checks to ports 443 and 8883 succeeded. ESP-Hosted also reported host
version 3.1.0 with coprocessor version 0.0.0 and no SDIO mode TLV; verify the
onboard C6 firmware compatibility if heap changes do not stabilize transport.

To leave more internal memory for I2S/AES/SDIO DMA, the app now calls
`heap_caps_malloc_extmem_enable(0)` after the early I2S reservation and logs
internal DMA free/largest-block values on Xiaozhi chat errors. This is a
source-only change and built incrementally with ESP-IDF 6.1.1. The new app
image is 2,885,392 bytes (`0x2c0710`), SHA-256
`365BEDEFE44948DDCF40159C33E242CC8CF3185588C80DB49F6BF8500B61D079`, with 54%
of the smallest app partition free. The chat callback also now drops the
`ESP_ERR_INVALID_STATE` `hello`-wait cancellation, so it cannot replace the
underlying transport failure in the app state. That source-only change built
incrementally; the final image is 2,885,520 bytes (`0x2c0790`), SHA-256
`A20778912070F6446216D31988F9EF5A1AFC8CF8A018FEB1EDA760143BC3A268`. This
image has not been flashed: after closing
the serial monitor, Windows retained a stale COM4 registry mapping
(`Get-PnpDevice -PresentOnly` showed no serial device) and esptool could not
open the port. No flash data was written. Reconnect the board so COM4 is
present before the next flash and listening test.

Changing the BSP Kconfig option forced IDF to regenerate the configuration and
rebuild the full 1,938-target graph. Later source-only changes used a ten-step
incremental build, though IDF regenerated linker sections during linking.

### 2026-12-14: `ESP_ERR_INVALID_STATE (hello)` reported again

The user reports that `ESP_ERR_INVALID_STATE (hello)` returned on the latest
device attempt. This does not yet verify the latest source fix: the final app
image above (`tab5_native_hmi.bin`, SHA-256
`A20778912070F6446216D31988F9EF5A1AFC8CF8A018FEB1EDA760143BC3A268`) was
built but was not flashed. The Windows serial API still lists the stale COM4
name, while Plug-and-Play reports no present serial device, so there is no new
serial trace or way to identify the firmware currently running on the board.
The ESP-IDF Python environment is healthy (`esptool v5.7.0`), but its
`serial.tools.list_ports` probe also reports `no ports found`.

In the source, a canceled `hello` wait caused by transport closure is now
logged as `CHAT_HELLO_CANCELLED_BY_TRANSPORT` and ignored as a secondary error.
The pinned chat component confirms that the transport-disconnected handler sets
its `CANCELLED` event bit, which the pending `hello` wait maps to
`ESP_ERR_INVALID_STATE` with source `hello`. An explicit chat stop also sets
that bit, so this code alone does not distinguish a link loss from a requested
stop; the preceding transport error is needed to establish the link failure.
After the Tab5 reappears as a present serial device, flash only this app image
at `0x20000` and capture the transport/TLS/DMA messages immediately before
the Xiaozhi state change. That will distinguish an old image from a remaining
transport failure on the patched image. No Wi-Fi or activation credentials
were requested or recorded.

### 2026-12-14: Trace official keyboard editing path

The official keyboard component drains queued HID events in its own task. The
app adapter suppresses a repeated key/modifier pair until it receives the
zero-key release event, then queues each accepted press for the LVGL task.
The Settings page translates HID usages to text, Backspace/Delete actions, or
SSID/password-field actions. Existing diagnostics expose only press/release,
suppressed-repeat totals, semantic edit actions, and password character/byte
counts; they do not log key usages or text.

The source alone does not explain the report that one interaction adds three
characters. On a safe retest with temporary text, one digit should produce one
`action=append` and increment the password character count by one. Backspace
should produce `action=backspace`; Delete should produce `delete_at_end` or
`delete_forward`; Enter should produce `enter_to_password` or `submit`. This
trace distinguishes repeat events from key mapping and text-field behavior.
No key-mapping change is justified before that trace, and it remains pending
because Windows and the ESP-IDF serial enumerator currently find no Tab5 port.

### 2026-12-14: PSRAM-preference Xiaozhi image flashed and booted

COM4 reappeared as `USB Serial Device` (`USB VID:PID=303A:1001`). With no stale
monitor process present, esptool 5.7.0 wrote only the P4 app image at
`0x20000`; it reported `Hash of data verified` and hard-reset the board. The
image is 2,885,520 bytes with SHA-256
`A20778912070F6446216D31988F9EF5A1AFC8CF8A018FEB1EDA760143BC3A268`. No
partition table, NVS, OTA metadata, or C6 firmware was written.

A single ESP-IDF monitor confirmed boot from `ota_0` at `0x20000`. The running
ELF prefix `665516f19...` matches local ELF SHA-256
`665516F1998AB245340A33A5B34C34EEF9141B38499B57502ED5F883B409ABF6`. Startup
logs show the Tab5 v3 display and touch initialized, the 1280x720 Chinese
landscape shell, both Chinese font probes present, early I2S initialization,
and `heap_caps_malloc_extmem_enable(0)` active. Internal DMA free memory was
366,251 bytes before I2S and 358,463 bytes after. USB MSC and the official
Ext.Port1 keyboard reported ready. The GPIO ISR service logged “already
installed” during keyboard startup; the keyboard driver accepts that existing
service and completed initialization.

The monitor remains attached for UI-triggered network testing. No Wi-Fi or
Xiaozhi events had arrived at this log update: the app initializes Wi-Fi when
Settings opens, and saved credentials require the explicit “Connect Saved”
action. The current retest therefore has verified flash and boot only; network
reconnect, Xiaozhi transport/MCP, listening, and keyboard editing still need
their UI actions and runtime evidence.

### 2026-12-14: Trace Xiaozhi listening watchdog reset

The user confirmed saved Wi-Fi connects, Xiaozhi reaches audio readiness, and
tapping “Start Listening” restarts the board. The COM4 monitor captured the
latest pre-reset sequence: Xiaozhi transport and MCP initialization succeeded,
the Opus audio channel opened, and the Tab5 microphone and speaker codec paths
both opened. `AUDIO_SESSION_STARTED` and the Listening state were logged just
before boot ROM reported `rst:0x7 (HP_SYS_HP_WDT_RESET)`. This narrows the reset
to after the audio tasks are started; it does not yet identify the failing
instruction. The log had no useful panic backtrace, and this build has
`CONFIG_ESP_COREDUMP_ENABLE_TO_NONE=y`.

To locate the blocked or failing stage on the next run, the capture task now
logs its core and stack high-water mark, then one-time start/completion markers
around the first I2S read, Opus encode, and packet send. It also reports sparse
frame progress. The playback task logs its core and stack high-water mark, and
task priorities/stack sizes are recorded when the session starts. This adds
diagnostics only; it does not change the audio path behavior.

ESP-IDF 6.1.1 built the instrumented image incrementally in nine Ninja steps;
the only application source recompiled, and linker section generation reported
that section names were unchanged. The image is 2,887,040 bytes with SHA-256
`2115C974380F837E4509ED9B896EC8C22D3F97A19A390E501C7F5545D7A43B4B`; its ELF
SHA-256 is
`1D54FC2DE45CC4A9962ED11C4773FFEB41CC6281F92330B5251FF8FF6E641A50`.
Esptool 5.7.0 wrote and verified only this app image at `0x20000`, then reset
the board. The monitor confirmed boot from `ota_0`; the on-device ELF prefix
`1d54fc2de...` matches the local ELF. Partition table, NVS, OTA metadata,
storage, coredump partition, and C6 firmware were not written.

The filtered serial capture established the failing boundary: the microphone
read returned code 0 in 19 ms; the capture task then logged
`CAPTURE_FIRST_OPUS_ENCODE_BEGIN`, but never logged the matching completion
before `HP_SYS_HP_WDT_RESET`. The playback and capture tasks both ran on core 1;
the capture stack high-water mark after the I2S read was 5,308 bytes, out of
6,144. The first network audio packet had not yet been sent. Wi-Fi, MCP (two
tools), and audio-channel setup had completed. This localizes the reset to the
first Opus encode call or its immediate stack/runtime effects; it does not yet
prove the encoder library itself is defective.

As a focused stack-space hypothesis test, the next app-only image increases
only the capture task stack from 6 KiB to 12 KiB. Playback stays at 6 KiB and
all phase logging remains enabled. The next board run will determine whether
the Opus encode returns and reports its new stack high-water mark.

Build/flash environment note: in a fresh PowerShell command, `python -m esptool`
resolved to the unrelated Python 3.13 ARM64 installation and failed with “No
module named esptool”; that attempt did not write flash. The working invocation
is `C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe -m esptool ...`,
which reports esptool 5.7.0. For focused serial capture, IDF Monitor's
`--print-filter` entries are whitespace-separated (not comma-separated), and
start its command in a PTY so Ctrl+] can release COM4 cleanly.

### 2026-12-14: Give Xiaozhi playback decode a measured stack budget

The prior playback panic backtrace reached `quant_all_bands` /
`celt_decode_with_ec`; stack-boundary analysis showed the 6 KiB playback task
overflowed by about 1.4 KiB, for an observed peak of roughly 7.5 KiB. The
capture task had separately been measured at about 21.6 KiB peak. The audio
task configuration now gives capture 32 KiB in PSRAM and playback 12 KiB in
internal RAM. The capture task uses `xTaskCreateWithCaps` and is reclaimed with
`vTaskDeleteWithCaps`; phase logs report decode/write completion and periodic
playback progress.

ESP-IDF 6.1.1 built `build_bsp_smoke` successfully. The app image is 2,888,336
bytes (0x2c1290), SHA-256
`B5EDDEAF507C0C57B5FAFF4E67490E3129A3708C996C007EFCB460BA9B1F2D81`.
Esptool 5.7.0 wrote and verified only this image at `0x20000`; the P4 was
identified as revision v1.3 and hard-reset after flashing. No partition table,
NVS, OTA metadata, storage, or C6 image was written. Adding
`C:\Espressif\tools\riscv32-esp-elf-gdb\17.1_20260402\riscv32-esp-elf-gdb\bin`
to PATH keeps panic decoding available in IDF Monitor.

On the flashed build, the audio heap snapshot was 33,927 bytes internal free
with a 14,336-byte largest internal block; PSRAM had about 31.6 MB free. The
playback task started with 12 KiB and initial stack high-water mark 9,848
bytes. The capture stack address was confirmed external (`external=1`) and its
first read succeeded. First Opus encode completed in 28 ms, emitted 245 bytes,
and the first send returned `ESP_OK`. A later capture run reached 64 frames
with zero read, encode, or send errors and stopped without resetting. At this
log update, the service had entered `WAITING_FOR_REPLY`, but no incoming packet
had yet reached `PLAYBACK_FIRST_OPUS_DECODE_BEGIN`; therefore decoder stack
margin, speaker write, audible playback, and the original playback crash are
not yet verified on this image.

### 2026-12-14: Trace Xiaozhi utterances that wait without a reply

On the first stack-adjusted image, the audio task completed capture/Opus encode
and `esp_xiaozhi_chat_send_audio_packet()` returned `ESP_OK`; a longer capture
reported 64 frames with zero read, encode, or send errors. The UI remained in
`WAITING_FOR_REPLY` (state 10). A later control event was `SERVER_GOODBYE`
(command type 10), with no observed TTS start or valid incoming audio packet.
This means playback had not begun, so the 12 KiB decoder stack remains
unverified on hardware.

Source review of the pinned managed `esp_xiaozhi` component shows control JSON
uses MQTT while Opus audio uses encrypted UDP. `ESP_OK` from UDP send means the
local socket sent the full datagram; it does not confirm remote delivery or
speech recognition. The component invokes the application packet callback
only after validating sequence/length and decrypting an incoming UDP packet.
This narrows the next diagnostic split to microphone signal, server-side
control response, and accepted UDP reply packets.

A follow-up diagnostic build adds bounded microphone level summaries
(`mean_abs`/`peak`), logs the result of sending the stop-listening control
message, records incoming control message `type` and byte length without JSON
body/text, and logs counts/sizes for valid incoming Opus packets. It never
logs PCM samples, transcripts, Wi-Fi names, or credentials. ESP-IDF 6.1.1
built the image successfully at 2,889,344 bytes (0x2c1680), SHA-256
`235D78C4B187E0E76A126DEA5CCB03EA53B78C1EE2E2C07D5065CF3A10C51263`.
Esptool 5.7.0 wrote and verified only the app at `0x20000`; COM4 reset the
ESP32-P4 rev v1.3 and IDF Monitor captured a clean boot. On-device logs then
confirmed MQTT control receive (`hello` and MCP), UDP probe RTTs of about
66–394 ms, first Opus encode (246 bytes), and first UDP send (`ESP_OK`). The
capture ran 148 frames and `send_stop_listening` returned `ESP_OK`. Reported
input levels were mean absolute 704 / peak 14,716 in the first 8-frame window,
then mostly mean absolute 9–17 / peak 35–59; the final partial window was 65 /
405. No `tts` control message or valid incoming Opus packet was observed. After
about 66 seconds in `WAITING_FOR_REPLY`, the device received a `goodbye` JSON
message and transitioned to disconnected. The user has not yet confirmed
whether they spoke clearly into the built-in microphones during that capture;
until that is established, the low PCM levels cannot be attributed to a board
or software input-path fault. Decoder stack margin, speaker write, audible
playback, and the original playback panic remain unverified.

### 2026-12-14: Xiaozhi round trip and Opus playback verified

The user retested the current app-only image by speaking a short phrase and
confirmed that Xiaozhi returned a response and played it normally. This is the
first successful on-device end-to-end confirmation after the task-stack
changes: capture, Opus encode/send, server response, incoming Opus decode, and
speaker output all completed without the earlier restart. The earlier
148-frame run with mostly near-zero level windows remains inconclusive because
the user was unsure whether they spoke clearly during that specific capture;
it is not evidence by itself of a microphone hardware or gain fault.

COM4 logs for the successful round trip recorded `stt` and `tts` control
messages, TTS entering `SPEAKING`, valid incoming Opus packets, a successful
first decode (2,880 output bytes in 61 ms), and a successful first speaker
write. Playback reached 64 decoded frames with zero decode or write errors and
no crash was observed. The playback task's post-decode stack high-water mark
was 2,136 bytes. In ESP-IDF 6.1.1 this API reports bytes, so the 12,288-byte
stack had about 10,152 bytes in use and 2,136 bytes (about 17%) still unused at
the most demanding point observed so far. ESP-IDF defines this as the minimum
free stack seen since task creation and says lower values mean the task came
closer to overflow. Its RAM guide recommends measuring after peak workloads
and keeping some headroom for unexpected increases. This one successful reply
is useful evidence, but it does not exercise every possible decoder path. Keep
the current 12 KiB internal playback stack for now and retain the high-water
measurement through longer and repeated TTS playback before considering a
stack-placement or size change. The earlier audio-session heap snapshot had
14,336 bytes as its largest internal block, so a 16 KiB internal stack would
not fit that observed allocation state.

The capture path still uses a 32 KiB PSRAM stack, confirmed external by the
runtime address check, and its earlier Opus encode/send completed successfully.
Microphone gain remains at the application override of 12 dB. Do not change it
based on the earlier low-level capture windows alone: that run's spoken input
was not confirmed, while the latest full round trip confirms usable capture
for at least one utterance. Revisit gain only if a clearly spoken, controlled
capture continues to show low levels or poor recognition.

This verification used the existing image with SHA-256
`235D78C4B187E0E76A126DEA5CCB03EA53B78C1EE2E2C07D5065CF3A10C51263`, flashed
only at P4 app offset `0x20000`. The SD card was absent in the later browsing
logs, so SD probe timeout messages are unrelated to the Xiaozhi result. No
passwords, activation codes, PCM samples, or transcript contents were logged.

Stack high-water units are documented in the [ESP-IDF 6.1.1 ESP32-P4 FreeRTOS reference](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/system/freertos_idf.html); the workload and headroom guidance is in its [RAM usage guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-guides/performance/ram-usage.html).

Additional source review found a concrete microphone-gain difference: the
ES7210 driver initializes the selected microphone channels at 30 dB, after
which the Xiaozhi capture path explicitly overrides them to 12 dB. The local
Tab5 BSP API example demonstrates a 42 dB input setting. No gain change has
been made yet; first confirm whether the low-level capture windows coincided
with clearly spoken audio, then test gain as a single controlled variable.

### 2026-12-14: Xiaozhi reactivation feedback build and flash

The Xiaozhi page now immediately shows a reactivation status when its button is
pressed. If the service finds that transport or listening is already active,
it republishes the current state so the temporary status does not remain
stuck. ESP-IDF 6.1.1 built the app successfully; the image is 2,892,944 bytes
(`0x2c2490`), SHA-256
`EDFEFDEEA0542AE4218819A7398E4BECB59FDDD4C145254692649CF7A8C0E32E`, with 54%
free in the smallest app partition. A stale IDF serial monitor held COM4; it
was closed to release the port. Esptool 5.7.0 wrote and verified only the P4
application at `0x20000`, then hard-reset the board. COM4 is present again.
The first post-flash UI check and its COM4 trace are recorded below. A later
app-only image adjusted the active-session reactivation behavior and audio
session recovery.

### 2026-12-14: Reactivation feedback serial trace

Attached ESP-IDF Monitor to COM4 with `--no-reset`. For the user's reported
single reactivation tap, the log showed `XIAOZHI_PAGE_ACTION action=reactivate`
at 20:14:38 and again at 20:14:39. Both were followed by
`SERVICE_STATE state=9`, which is `LISTENING`. The service was already in the
active auto-listening state and immediately republished it, explaining why the
temporary reactivation text was replaced almost at once. The two action lines
may represent a second touch or duplicate event; the capture alone does not
distinguish them.

The same trace later showed TTS starting at 20:14:41; the first Opus decode and
speaker write both returned code 0. At 20:14:45 the server sent `goodbye` near
TTS stop. Auto-listening then attempted to start another session, but the
Xiaozhi component reported `No session, open audio channel first`; the service
entered `FAILED` and then `DISCONNECTED`. This is a separate reconnect-ordering
issue that the subsequent image addresses by waiting for the channel-closed
event before opening the next audio session. The serial monitor exited cleanly
after capture.

### 2026-12-14: Reactivation state confirmed on updated image

The follow-up ESP-IDF 6.1.1 app image is 2,893,984 bytes (`0x2c28a0`),
SHA-256
`C5BC4CE3A839E6D3D3214435532BE87D416B57C25BB0FFC7661CD234031D5E2F`.
Esptool 5.7.0 wrote and verified only the P4 `ota_0` application at
`0x20000`; the partition table, NVS, alternate OTA slot, storage, and ESP32-C6
firmware were not written.

On the updated image, the user confirmed that pressing Reactivate while a
conversation was active left the status visible and allowed the existing
conversation to continue. In source, the active-state path reports
`already_active` and returns without queuing a new transport connection, so it
preserves the current Xiaozhi session.

The earlier COM4 trace captured a `goodbye` event followed by an attempted
audio open before the old channel had closed, which failed with
`No session, open audio channel first`. The updated service now records that
reopen is pending on `goodbye`, waits for `COMMAND_AUDIO_CHANNEL_CLOSED`, and
then opens the next audio channel. A subsequent COM4 capture confirmed the
post-TTS part of this path: after `CHAT_TTS_STATE stop`,
`AUDIO_SESSION_STOPPED drain=1` was followed by
`AUTO_LISTENING_TRIGGER reason=tts_stopped`, a fresh audio session, and
`AUTO_LISTENING_STARTED mode=auto`. The user confirmed that continuous
conversation worked. Automatic listening resumed after TTS without the old
`No session, open audio channel first` error during that turn.

The same capture then recorded `CHAT_ERROR_HEAP source=udp_probe_timeout`,
`CHAT_ERROR code=ESP_ERR_TIMEOUT`, and an audio stop at capture frame 294;
the Xiaozhi service moved to `FAILED`. Earlier in that capture, UDP RTTs of
about 130 ms and 103 ms had succeeded. The pinned UDP implementation sends an
authenticated probe, retries at about 1 and 3 seconds, and fails the channel
at 5 seconds if it receives no matching authenticated pong. Thus automatic
listening did restart, but this run also exposed an intermittent UDP health
timeout in the following listen window. The component currently ignores the
probe `send()` result and does not log retry results, so this trace cannot
distinguish a failed outbound probe from missing or rejected pong traffic.
The cause is not established; preserve the timeout as an open reliability
issue and collect probe send/result and Wi-Fi link-state evidence before
changing retry or probe policy.

### 2026-12-14: UDP timeout diagnostic image flashed and observed

The Xiaozhi service now emits a read-only `CHAT_UDP_HEALTH` snapshot when the
pinned UDP component reports `udp_probe_timeout`. The snapshot includes UDP
state, probe sequence, retry count, age of the last accepted PONG, and Wi-Fi
service state. Probe timing and retry behavior are unchanged.

The incremental ESP-IDF 6.1.1 build completed successfully. The image is
2,894,592 bytes (`0x2c2b00`), SHA-256
`412CFF4626D618DEBAAB7CCF6614D615F64962740DC692B53F15220F34673EAB`.
Esptool 5.7.0 wrote only the P4 `ota_0` app at `0x20000` using the generated
DIO/40 MHz/16 MiB settings and reported `Hash of data verified`. The board was
identified as ESP32-P4 revision v1.3. No partition table, NVS, OTA metadata,
storage, or ESP32-C6 firmware was written.

A live COM4 capture during the user's test showed Xiaozhi connected, a 64-frame
TTS playback with zero decode/write errors, then `AUTO_LISTENING_TRIGGER
reason=tts_stopped` and a successful new capture, Opus encode, and packet send.
UDP RTT probes measured about 57 ms and 110 ms. No `udp_probe_timeout` occurred,
so this run did not exercise the new `CHAT_UDP_HEALTH` failure snapshot. The user
confirmed that the conversation completed and automatic listening resumed.

During audio reopen, the I2S driver logged `i2s_channel_disable` errors saying
the channel had not been enabled. Codec open and subsequent capture succeeded;
keep this as a nonfatal observation to revisit if audio restart failures recur.
The boot log also reported a host/co-processor ESP-Hosted version mismatch, but
the Wi-Fi service initialized and obtained an IP address in this run.

For this run, `idf.py app-flash` was first invoked from a plain shell without
loading the project's environment helper and failed before writing flash: it
resolved a missing per-user Python environment and lacked the exported
`ESP_IDF_VERSION`. The successful flash used the installed esptool 5.7.0
through `C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe`. For
future `idf.py` commands, first dot-source `tools/idf-env.ps1`; it sets the
installed tool, Python, constraints, and version paths for this machine.

### 2026-12-14: final source audit and unflashed build record

The final local ESP-IDF 6.1.1 build succeeded after a CMake reconfigure. The
reconfigure completed in 119.1 seconds and generation took 4.1 seconds. The
application fits the 6 MiB `ota_0` partition. This newer build was not flashed;
the board remains on the diagnostic image recorded above.

Local app BIN: 2,891,440 bytes (`0x2c1eb0`), SHA-256
`F13B09170EE7F7CEBD39996AD986A2ABC4BCAD6F115987ABF65D45837EDCAE40`.
Local ELF: 26,873,760 bytes, SHA-256
`598E33DC14D6F5906CF2EAA7505489FFAB536F225D42C8F75E38AD0E551DB08A`.
The ELF, BIN, linker map, object files, archives, and build directories are
ignored and are not part of the Git release.

Reconfigure emitted non-fatal Kconfig notifications from ESP-IDF and the
ESP-Hosted component: upstream Kconfig deprecations/choice warnings, a
`TINYUSB_NET_MODE` choice mismatch, and an ESP-Hosted reset-GPIO default of 54
clamped to the active SDIO range `[15, 15]`. Existing local `sdkconfig` values
also differ from current Kconfig defaults for flash deep-power-down and the
interrupt watchdog timeout. The configure completed and the build succeeded;
`sdkconfig` remains machine-local and is ignored, while project-specific build
settings are recorded in `sdkconfig.defaults`.

The source audit left these verification items open: SDMMC media access still
needs a FAT32 card; the intermittent Xiaozhi UDP probe timeout has not recurred
under the diagnostic snapshot; Wi-Fi `输` glyph rendering and precise
Backspace/Delete behavior need one focused device check; repeated TTS should
measure playback stack headroom and investigate one earlier receive-queue drop;
and the external machine-control protocol has not been specified. No test suite
was run and no board flash was performed during this final audit.
