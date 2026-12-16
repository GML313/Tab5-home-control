---
name: tab5-native-firmware
description: "Tab5 Native HMI（ESP32-P4 / ESP-IDF 6.1.1）的确定性开发、构建、字体生成、COM 口烧录、回读校验、启动验证和版本归档工作流。"
whenToUse: '当任务涉及 Tab5-home-control 仓库的固件代码、UI 中文字体、sdkconfig、编译、烧录/校验、版本发布或内存盘点时加载。'
---

# Tab5 Native 固件工作流

目标：所有改动定稿后只做一次最终构建，并用可核对的产物交付；避免反复全量重编译、环境误用以及“改了但没有重新生成/重新配置”。

## 仓库根与路径约定

- 本 skill 属于 **Tab5-home-control** 仓库，以该仓库最近的 `.git` 祖先为仓库根。
- 下面所有路径都相对仓库根。先进入仓库根再执行命令；如果当前会话目录在仓库外，先切到含 `.git` 的目录。
- 仓库内 `build-tab5.ps1` 是当前构建入口；上一级目录的旧副本不作为主流程。
- 不把本机绝对路径写进仓库脚本或本文档；IDF、工具链和 esptool 都通过环境或 EIM 元数据解析。

## 项目事实

- 目标：ESP32-P4，M5Stack Tab5，ESP-IDF 6.1.1。
- 构建目录：`build_bsp_smoke`；构建入口：`build-tab5.ps1`。
- IDF 解析器：`tools/idf-env.ps1`。
  - EIM **不会**设置 Windows 用户级/系统级 `IDF_PATH` 等全局变量；它只生成每个版本的 PowerShell activation script。
  - `tools/idf-env.ps1` 的顺序：显式 `-IdfProfile`/`TAB5_IDF_PROFILE` → 当前已可用的 `IDF_PATH`+`IDF_PYTHON_ENV_PATH` → 从 `eim_idf.json`（或 `-EimConfig`/`EIM_IDF_JSON`）选择安装项并加载其 activation script。
  - 解析后设置 `IDF_PATH`、`IDF_PYTHON_ENV_PATH`、`PYTHON`，并沿用 EIM 的 PATH。
- 组件缓存：优先 `IDF_COMPONENT_CACHE_PATH`；否则已有的 `../.idf-component-cache`；否则仓库内 `.idf-component-cache`（已加入 .gitignore）。
- 串口：默认 `COM6`，烧录 460800 baud，USB-Serial/JTAG；每次烧录前确认端口。
- 分区：`ota_0` 从 `0x20000` 开始，6 MiB；bootloader `0x2000`、分区表 `0x8000`、otadata `0xf000`、NVS `0x9000`。
- 当前基线（2026-12-16）：镜像 5,536,224 B（SHA-256 `0A089D2BE8645FAA37A0D21913DF379C648B463E680D85900383FEACBF3803CC`），App 分区剩余 755,232 B（约 12%）。28 px GB2312 字体位图约 2.42 MB。
- 版本归档：仓库上一级的 `../artifacts/Tab5-home-control-<commit>-<feature>-<yyyyMMdd>/`（相对路径）。
- 交接文档：`README.md`、`docs/TASK_MEMORY_AUDIT.md`、归档内 `BUILD_INFO.md` / `FLASH_RESULT.md`。

## 硬规则

- 不要在用户未明确要求时烧录；烧录默认只写应用分区 `0x20000`，除非 bootloader、分区表或分区布局确实变化。
- 不要把生成的 `sdkconfig` 当源文件手改；以 `sdkconfig.defaults` 为准。
- 所有源码、字体和配置定稿后，再运行最终构建。
- 构建和烧录可能超过工具默认超时：用后台作业，结束后取日志；不要用超时中断来“试”。
- 字体脚本 `tools/generate_ui_fonts.ps1` 必须保持 **UTF-8 with BOM**（Windows PowerShell 5.1 会错误解析无 BOM 的中文字面量）。
- 未获得用户实机确认前，文档只能写“编译/烧录/启动通过”，不能写“功能已验证”。
- 交付镜像前同步更新：镜像大小/SHA-256、App 分区余量、任务表、静态段、字体占用、归档内校验和。

## 工作流

### 0. 先分类、再动手

确认属于哪类变化，只读最小必要范围：

- 代码/UI/音频/媒体：`git status --short`、目标文件、`README.md` 相关章节。
- 中文字体/新中文文案：`tools/generate_ui_fonts.ps1`、`tools/font_extra_gb2312.txt`、字体生成后的大小。
- Kconfig / sdkconfig：`sdkconfig.defaults`，以及会改变任务/内存的配置。
- 版本/交付：`../artifacts`、`docs/TASK_MEMORY_AUDIT.md`。

注意：`git diff` 对大型生成字体没有阅读价值；用 `git diff --stat`。

### 1. 完成源码改动

- 先完成所有必要改动，再进入生成/构建。
- 新增任务时记录任务名、栈大小、栈位置、创建方式；新增静态大对象时记录符号大小。
- 改完代码后可以先增量编译查编译错误，但不要在这时就开始最终字号/配置的完整构建。

### 2. 字体门禁（涉及新中文或字体覆盖时）

1. 判断需求：
   - 仅 UI 新文案：重跑脚本；脚本会扫描 `main/` 下 C/H 的 CJK 字符。
   - 需要显示文件名等外部中文：评估是否扩大字符集。当前 28 px 已含 GB2312 全字库，22 px 只含 UI 子集。
   - 若再加字符，先估算 Flash：当前 App 分区余量只有约 757 KB。
2. 如果只缺少量字，优先补入 `tools/font_extra_gb2312.txt` 或源字符串，不要再次无脑扩成整库。
3. 运行字体脚本（在仓库根）：
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\generate_ui_fonts.ps1
   ```
   确认生成日志显示 `tab5_ui_zh_28.c` 和 `tab5_ui_zh_22.c`。
4. 28 px 位图超过 1 MiB 时必须确认 `CONFIG_LV_FONT_FMT_TXT_LARGE=y` 已生效。
5. 字体生成在最终构建之前完成。生成后不要用会移除 BOM 的写入方式覆盖脚本。

### 3. 配置门禁

- 只改 `sdkconfig.defaults`；构建脚本在 `sdkconfig.defaults` 比 `sdkconfig` 新时会自动调用 `reconfigure`，也可以显式传 `-Reconfigure`。
- 若仍看到配置未生效，检查 `-Reconfigure` 是否真的执行，并核对最终 `sdkconfig`。
- 关键开关示例：`CONFIG_LV_FONT_FMT_TXT_LARGE`、`CONFIG_LV_FONT_MONTSERRAT_28`、`CONFIG_FATFS_LFN_HEAP`。

### 4. 单次最终构建

在仓库根运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build-tab5.ps1 -BuildDirectory build_bsp_smoke -Jobs 8
```

- 脚本会自动解析 IDF（无需先手动 dot-source profile），并设置组件缓存、组件管理器和 py 环境。
- 只有需要强制重配时才加 `-Reconfigure`。
- 不要再写裸 `cmake --build` 命令：当前环境可能找不到 cmake，或在需要重配时因为缺少 IDF_PATH 失败。
- 命令超过工具超时时，包装成后台作业，结束后读日志；不要反复启动同一构建。
- 构建成功检查：
  - 出现 `Firmware:`、`Size:`、`SHA-256:`。
  - 镜像小于 6 MiB；记下 App 分区剩余百分比。
  - 若剩余空间过小（当前约 12%），先评估是否需要压缩字体/缩减字库，再决定是否交付。

### 5. 仅在用户要求时烧录

在仓库根、同一个 PowerShell 进程里加载 IDF 解析器，再使用其中的 Python 和 esptool：

```powershell
. .\tools\idf-env.ps1
Get-CimInstance Win32_SerialPort | Where-Object DeviceID -eq 'COM6'
& $env:PYTHON -m esptool --chip esp32p4 -p COM6 -b 460800 chip-id
```

仅应用变化时只写 `0x20000`，并使用归档里的镜像：

```powershell
. .\tools\idf-env.ps1
& $env:PYTHON -m esptool --chip esp32p4 -p COM6 -b 460800 write-flash 0x20000 ..\artifacts\<version>\tab5_native_hmi.bin
```

回读校验，必须看到 `Verification successful (digest matched)`：

```powershell
. .\tools\idf-env.ps1
& $env:PYTHON -m esptool --chip esp32p4 -p COM6 -b 460800 verify-flash 0x20000 ..\artifacts\<version>\tab5_native_hmi.bin
```

只有 bootloader/分区表/otadata 也变化时才按 `flash_args.txt` 完整写入；否则不要碰 NVS、otadata 和 C6 协处理器。

如果执行策略拦截 dot-source，先在同一个 PowerShell 进程执行 `Set-ExecutionPolicy -Scope Process Bypass -Force`；脚本类命令则统一通过 `powershell -NoProfile -ExecutionPolicy Bypass -File ...`。

### 6. 启动验证

- 抓取 15–30 秒 COM6 启动日志（115200 baud）：
  ```powershell
  . .\tools\idf-env.ps1
  & $env:PYTHON .\tools\capture_boot.py COM6 15 ..\artifacts\<version>\logs\boot.log
  ```
  该脚本会复位设备；不要在用户正在交互时无意复位。
- 核对：`Loaded app from partition at offset 0x20000`、App version、ELF SHA 前缀、显示/键盘/电池/存储初始化、无 panic/重启循环。
- 若进入小智页，可看到 `VOICE_MUSIC_PREPARE_STARTED` / `VOICE_MUSIC_PREPARE result=... songs=...`。
- 已知非致命噪声，不要当故障追：
  - BSP 的 `Long filenames on SD card are disabled in menuconfig!`：它检查的是旧符号 `CONFIG_FATFS_LONG_FILENAMES`；实际为 `CONFIG_FATFS_LFN_HEAP=y`，长文件名已启用。
  - `gpio_install_isr_service(...): GPIO isr service already installed`。
- 使用 PowerShell 重定向日志会写成 UTF-16；用 `Get-Content -Encoding Unicode` 读取，或转成 UTF-8 后归档。
- `git diff --check` 会报生成字体文件末尾多一个空行；这是 `lv_font_conv` 输出格式的噪声。若需消除，改生成器并在重打版本前重新生成字体，不要只手改字体文件。

### 7. 归档与文档

归档目录（仓库上一级 `../artifacts`）至少包含：应用 bin/elf、bootloader/partition-table/ota_data_initial、`flash_args.txt`、`BUILD_INFO.md`、`FLASH_RESULT.md`、`logs/build.log`；烧录后再加 `logs/flash.log`、`verify-flash.log`、`boot.log`、`SHA256SUMS.txt`，最后打包 zip。

同步更新：

- `README.md`：当前构建大小/哈希、MCP 工具数、功能描述、未验证项。
- `docs/TASK_MEMORY_AUDIT.md`：新增任务行、栈合计、静态段大小、镜像指纹和 App 分区余量。
- `BUILD_INFO.md` / `FLASH_RESULT.md`：只写实际做过的验证，不要把编译成功写成功能确认。

### 8. 用户验收

- 汇总具体上板步骤交给用户。
- 用户确认后，把结论写入 README、内存盘点和归档记录；固件未变时不需要重编译。
- 改动未提交时，明确告知工作区仍未提交；用户要求后再做提交/打标签。

## 本工作流针对的已知弯路

- 先构建、后发现字体/配置未定稿，导致多次全量重编译。
- 修改 `sdkconfig.defaults` 后直接构建，大字体配置未生效，编译 15 MB 字体源后报 `bitmap_index` / `LV_FONT_FMT_TXT_LARGE`。
- 直接执行 `build-tab5.ps1` 被执行策略拦截，或裸 `cmake --build` 缺少 IDF 环境。
- 字体生成脚本写成无 BOM UTF-8，Windows PowerShell 误解析中文并报语法错误。
- 未先核算 Flash 余量就扩成 GB2312 全字库（约 +2.4 MB，余量降至 12%）。功能满足，但应先做成本门禁。
- 文档状态在“已编译/已烧录/用户已验证”之间滞后，需在确认后一次性更新。
- 为 BSP 的过时长文件名误告警和构建日志编码做无效排查。
