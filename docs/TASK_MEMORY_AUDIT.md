# Tab5 HMI 任务与内存盘点

- 盘点日期：2026-12-20（音量/循环控制版 + 小智语音音量工具）；任务与栈配置按 2026-12-20 最新构建重新核对
- 对应工作区：改动未提交（镜像构建时应用版本为 `421a768-dirty`，基于 `421a768` 加音量/循环控制及小智音量工具改动）
- 对应镜像：`tab5_native_hmi.bin`，5,618,448 B（0x55BB10），SHA-256 `48D9840E1C1EE2E46470A83E14FFFB2F1EFA0C81EEF73359C04DAB7BB35DB6F5`；ELF SHA-256 `8C5B9D1E4DE100952D5FEDC56F817B9F8F1A2C1A9B37E27310AE52990A7648BC`。本版于 2026-12-20 21:51–21:52（Asia/Shanghai）写入 COM6 应用分区 `0x20000`；写后校验和独立回读校验通过；20 秒启动日志确认 App version `421a768-dirty`、ELF SHA-256 前缀 `8c5b9d1e4`、显示初始化、`AUDIO_VOLUME percent=50 media=ESP_OK xiaozhi=ESP_OK`，窗口内无 panic/重启循环。本次启动键盘 I2C 初始化失败（未检测到键盘），触摸键盘可用，按用户此前要求不继续跟踪。
- 用户验证：2026-12-20 用户报告本版验证成功，Xiaozhi 语音调音量功能已通过实机确认。启动抓取窗口没有打开小智会话，因此归档启动日志中没有 MCP 调用记录；更早的音量/循环控制版已随本轮板载测试使用。
- 主要依据：源码、`sdkconfig`、当前 ELF 符号/段大小；不是全任务运行期峰值快照

> 统计口径
>
> - 下表的“栈大小”是 FreeRTOS 创建任务时配置的栈字节数，不是任务运行期高水位。
> - `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM)` 只把任务栈放到 PSRAM；任务控制块 TCB、队列、信号量等仍在内部 RAM。
> - 本工程直接创建的任务全部列出；组件/系统任务只列出当前可确认的主要项。MQTT/TLS、ESP-Hosted RPC/Wi-Fi 内部线程等还会按运行状态增加，完整运行时清单需要在固件里加一次性 `vTaskList` 诊断。
> - 运行时动态分配的 LVGL 对象、媒体预览像素（JPEG 解码按长边 1280 保留，最大 1280×1280，约 3.28 MB，位于 PSRAM）、音频解码输出帧缓冲（按需增长，最大 1 MiB，位于 PSRAM）、动态媒体目录（最多 1024 × 516 B × 2 个列表，位于 PSRAM）、上传临时缓冲（上传期间 16 KiB）和网络/TLS/HTTP 缓冲不在静态表里。

## 1. 本工程直接创建的 FreeRTOS 任务

| 任务名 | 栈大小 | 栈位置 | 优先级 | 创建时机 / 生命周期 |
|---|---:|---|---:|---|
| `tab5_kb_ui` | 4,096 B | 内部 RAM | 5 | 启动时创建，常驻；键盘输入队列 |
| `tab5_status` | 6,144 B | PSRAM | 4 | 启动时创建，常驻；每 5 秒轮询电池/Wi-Fi |
| `tab5_wifi_svc` | 8,192 B | 内部 RAM | 5 | 首次使用网络时创建，常驻 |
| `tab5_xiaozhi` | 12,288 B | 内部 RAM | 5 | 首次打开小智时创建，常驻 |
| `usb_storage` | 6,144 B | 内部 RAM | 5 | USB 存储服务启动后创建，常驻 |
| `tab5_xz_capture` | 32,768 B | PSRAM | 7 | 小智语音会话期间存在 |
| `tab5_xz_play` | 12,288 B | PSRAM | 6 | 小智语音会话期间存在 |
| `tab5_media_scan` | 8,192 B | 内部 RAM | 5 | 进入音乐/图片页时创建，任务自删除 |
| `tab5_voice_prep` | 8,192 B | PSRAM | 5 | 进入小智页时扫描 SD/USB 音乐目录，完成后自删除 |
| `tab5_media_play` | 24,576 B | PSRAM | 5 | 点击播放时创建，任务自删除；2026-12-19 版 16 KiB 栈下 OGG 剩余 7,716 B，20 KiB+ 余量用于 FLAC |
| `tab5_pic_dec` | 8,192 B | PSRAM | 5 | 选择图片时创建，JPEG 解码与显示更新后自删除 |
| `tab5_hw_probe` | 6,144 B | 内部 RAM | 5 | 设置中执行硬件探测时创建，任务自删除 |
| `tab5_tonybot` | 4,096 B | PSRAM | 4 | 每次机器人按钮操作/探测时创建一个，任务自删除 |

**应用层栈合计（含任务控制块、队列等另算）：**

- 常驻内部 RAM：`4,096 + 8,192 + 12,288 + 6,144 = 30,720 B`（不含 IDF 的 `main` 任务）。
- 常驻 PSRAM：`tab5_status` = 6,144 B。
- 小智语音会话额外 PSRAM：`32,768 + 12,288 = 45,056 B`。
- 按需任务额外栈：内部 6,144 B（硬件探测）+ 8,192 B（媒体扫描）；PSRAM 24,576 B（音乐播放）+ 8,192 B（小智页音乐目录扫描）+ 8,192 B（图片解码）+ 每个机器人任务 4,096 B。

创建位置：

- [app_main.c](../main/app_main.c)
- [tab5_network_probe.c](../main/network/tab5_network_probe.c)
- [tab5_xiaozhi_service.c](../main/xiaozhi/tab5_xiaozhi_service.c)
- [tab5_xiaozhi_audio.c](../main/audio/tab5_xiaozhi_audio.c)
- [tab5_tonybot_service.c](../main/robot/tab5_tonybot_service.c)
- [usb_storage.c](../main/storage/usb_storage.c)
- [tab5_media_upload.c](../main/network/tab5_media_upload.c)（HTTP 上传任务由组件创建）

## 2. 主要组件 / 系统任务（估算）

| 来源/任务 | 栈大小 | 位置 | 说明 |
|---|---:|---|---|
| LVGL `taskLVGL` | 7,168 B | 内部 RAM | `esp_lvgl_port` 默认，优先级 4，常驻 |
| 小智 `xiaozhi_udp` | 8,192 B | 内部 RAM | UDP 音频任务；当前配置为静态栈，栈空间在 `.bss` 预留 |
| 小智 `xiaozhi_mcp` | 4,096 B/worker | 内部 RAM | 每个活跃 MCP worker；当前 `CONFIG_XIAOZHI_MCP_STACK_IN_PSRAM` 未开启，开启后才 PSRAM 优先、失败回落内部 |
| ESP-Hosted `eh_init` | 4,096 B | 内部 RAM | 启动时一次性任务 |
| ESP-Hosted SDIO | 4 × 4,096 B | 内部 RAM | `sdio_rx_buf`、`sdio_read`、`sdio_process_rx`、`sdio_write` |
| ESP-Hosted RPC RX/TX | 默认端口栈（约 4 KB/个） | 内部 RAM | 由组件配置；其他 RPC/Wi-Fi transport 线程按功能启动 |
| USB `usb_lib` | 4,096 B | 内部 RAM | USB Host 库任务，优先级 10，常驻 |
| USB MSC 后台任务 | 4,096 B | 内部 RAM | 从 `usb_storage` 的 `msc_host` 配置创建 |
| HTTP 上传服务 `httpd` | 8,192 B | 内部 RAM（IDF `httpd_start` 默认任务） | 首次取得 IPv4 后创建并常驻；优先级 5；监听 80 端口 |
| IDF 基础任务 | idle×2 1,536 B；Tmr Svc 2,048 B；esp_timer 3,584 B；esp_event 2,304 B；IPC 1,024 B；lwIP tcpip 3,072 B；main 3,584 B | 内部 RAM | 由 `sdkconfig` 配置，部分按需启动 |

未逐项展开：MQTT/TLS、部分 ESP-Hosted 内部线程、Wi-Fi/OTA 等组件任务。它们由库在特定功能启用时创建，数量随状态变化。

## 3. 非任务内存占用

| 项目 | 大小 | 位置 |
|---|---:|---|
| LVGL 初始堆（`work_mem_int.4`） | 65,536 B | 内部 RAM |
| LVGL 额外 8 个 PSRAM pool | 524,288 B | PSRAM |
| 媒体目录列表头（`s_media_file_list` + `s_media_scan_scratch`） | 32 B | 内部 RAM |
| 动态媒体目录条目（最多 1024 × 516 B × 2 个列表，按需） | 最多 1,056,768 B | PSRAM |
| 媒体 UI 文本缓存（6 行 × 256 B） | 1,536 B | 内部 RAM |
| 媒体 UI 项数组（6 项） | 48 B | 内部 RAM |
| `s_shell` 全局 UI 状态 | 8,508 B | 内部 RAM |
| 图片解码状态（generation/active/mux） | 约 16 B | 内部 RAM |
| 上传模块静态状态（URL/token/锁句柄，不含堆与任务） | 约 150 B | 内部 RAM |
| `s_audio_block` | 9,600 B | 内部 RAM |
| `s_wav_block` | 4,800 B | 内部 RAM |
| `s_udp_task_stack`（小智 UDP 静态栈） | 8,192 B | 内部 RAM（`.bss`） |
| 语音点歌状态（标题/待播路径/标志） | 约 800 B | 内部 RAM（`.bss`） |
| 当前 ELF 静态段 `.iram0.text` | 88,552 B | 内部 RAM |
| 当前 ELF 静态段 `.dram0.data` | 16,666 B | 内部 RAM |
| 当前 ELF 静态段 `.dram0.bss` | 32,912 B | 内部 RAM |
| 当前 ELF 静态段 `.dram1.bss` | 85,400 B | 内部 RAM |
| 音量/循环状态（`s_media_loop_mode`、`s_media_loop_mux`、`s_player_volume`、`s_volume_percent`、`s_volume_callback`） | 24 B | 内部 RAM（`.data`/`.bss`） |

Flash：

- 固件镜像：5,618,448 B（2026-12-20 音量/循环控制版 + 小智语音音量工具，已烧录并回读校验）。
- App 分区：6 MB，剩余 673,008 B（0xA44F0，约 10.7%）。
- `.flash.text` 2,030,296 B，`.flash.rodata` 3,482,012 B。
- 相对上一版音量/循环控制镜像（5,616,928 B）增加 1,520 B；`.dram0.data` 减少 8 B（移除 `s_audio_volume`），`.flash.text` 增加 716 B，`.flash.rodata` 增加 816 B，主要来自新增的 `self.audio_speaker.set_volume` MCP 工具和音量回调。
- 上传页面 HTML 共 12,770 B，嵌入 `.flash.rodata`（`tab5_media_upload.html_length`）。
- 28 px 字体位图占约 2,423,010 B（含 GB2312 全字库，本次未变）；22 px 字体位图约 80,516 B（新增界面字符后增加 1,242 B）。
- UI 图标 A8 mask 合计 30,464 B（麦克风 6,144；音乐、图片、机器人各 2,304；齿轮 1,024；大机器人 16,384），位于 `.flash.rodata`，来源 `main/ui/tab5_ui_icons.c`。

PSRAM 总容量：32 MB。PSRAM 目前主要由 LVGL heap、小智音频任务栈、媒体播放任务栈、状态任务栈、JPEG 解码像素缓冲（当前最多 3,276,800 B）、音频单帧输出缓冲（按需，最多 1 MiB）、动态媒体目录（最坏约 1.06 MB）、图片解码任务栈与任务数据、上传期间的 16 KiB 接收缓冲等占用。动态媒体目录的上限远大于实际常见用量；当前还没有大目录下的运行时余量数据。

## 4. 已实测项与结论

- 媒体列表扫描曾因 LVGL 64 KB 内部堆耗尽而崩溃；增加 8 × 64 KB PSRAM pool 后，14 个媒体文件（13 行音乐）测试通过。
- 固定 32 项静态上限已改为 PSRAM 动态目录（上限 1024）加六行分页 UI；尚未做 1024 项满容量、快速翻页或大目录下的运行时压力测试。
- OGG/Opus 播放任务已从 6 KB 内部栈改为 16 KB PSRAM 栈；实测播放成功后剩余 7,716 B 栈，崩溃问题已解决。
- 当前内部 RAM 最大的单一自定义静态块仍是 LVGL 的 64 KB 初始堆。
- 当前最大的自定义常驻内部任务栈为小智 worker（12 KB）和网络服务（8 KB）；媒体扫描为按需任务。
- 机器人操作每次创建 4 KB PSRAM 任务，快速连点可能短暂并发多个任务。
- 小智本地音乐链路（当时 7 个 MCP 工具、播放中暂停/语音回合结束后续播、退出小智页停止）已由用户在 2026-12-16 实机测试并确认需求达到；中文字体显示也已一并验证。
- 图片页全屏查看首版（5,535,728 B）和长边对齐改进版（5,536,224 B）均已编译通过（无编译警告），并先后写入 COM6 的 `ota_0`；两版均通过 `verify-flash` 回读校验，启动日志分别确认全屏层布局初始化和长边对齐全屏层初始化。长边对齐改进版已于 2026-12-16 烧录，用户实机确认全屏显示时图片长边与屏幕长边一致，且再次点击可返回预览。解码缓冲由 782×294（约 0.46 MB）提高到最多 1280×720（约 1.84 MB），全部在 PSRAM。
- 28 px 字体扩到 GB2312 全字库后，App 分区余量持续收紧；2026-12-20 小智语音音量工具版剩余 673,008 B（约 10.7%），需要继续关注 Flash 余量。
- 2026-12-17 UI 刷新版（5,568,384 B）已写入 COM6 的应用分区 0x20000，写后校验和独立回读校验均通过；20 秒启动日志确认新应用（1ee36ac-dirty、ELF SHA-256 前缀 1cdf8b451）、1280x720 显示启动、新的 1184x576 页面几何和图片全屏层，抓取窗口内无 panic 或重启循环。尚未进行触摸或视觉实机确认；此前各版的已验证结论不自动适用于本版。
- 2026-12-19 音频/图片/上传版（5,612,144 B，SHA-256 E738FC98...）编译通过，构建日志没有编译器警告或错误；ELF SHA-256 为 C7B733DA...。2026-12-20 仅写入 COM6 应用分区 0x20000，write-flash 写后校验和独立 verify-flash 均通过；20 秒启动日志确认 `Loaded app from partition at offset 0x20000`、App version `1ee36ac-dirty`、ELF SHA-256 前缀 `c7b733da4`、1280x720 显示启动，窗口内无 panic 或重启循环。
- 2026-12-20 用户反馈（针对 2026-12-19 板载版）：音乐/图片上传和目录翻页基本功能正常；物理键盘已装上，键盘检测问题不再跟踪。用户同时报告一个 FLAC 文件播放失败、全屏照片分辨率偏低。该 FLAC 随后已采集参数并定位、修复，见下文。
- 2026-12-20 最终 24-bit FLAC 修复版（5,612,368 B，SHA-256 FB542302...）编译通过，构建日志无编译器警告或错误。改动：JPEG 解码改为保留 1280 长边的 1280×1280 上限（最大像素缓冲约 3.28 MB PSRAM）；FLAC 接受 16/24/32 位 PCM，但 24/32 位在写扬声器前按打包小端 PCM 下转为 16 位，扬声器/I2S 始终使用 16 位；解码单帧输出缓冲上限 1 MiB，播放任务栈 24 KiB。2026-12-20 写入 COM6 应用分区 0x20000；写后校验和独立回读校验通过；20 秒启动日志确认 `Loaded app from partition at offset 0x20000`、ELF SHA-256 前缀 `565b5e288`、显示初始化和 `Official Tab5 keyboard ready on Ext.Port1`，窗口内无 panic/重启循环，且无诊断自动播放日志。
- 2026-12-20 FLAC 诊断：点名文件为 48 kHz、2 声道、24-bit、block size 4096；直接 24-bit I2S 会在 `i2s_channel_reconfig_std_slot` 阶段因 MCLK 需要 3 的倍数而失败（`mclk_multiple=256`），`esp_codec_dev_open` 仍返回 OK，产生噪声而非正常音乐。软件下转 16-bit 后，诊断测试版播放正常，用户已确认并手动结束；最终生产版移除了自动播放钩子。该 24-bit 文件大小 26,387,438 B，与播放失败无关。
- 图片清晰度修改（1280×1280 解码框）已随最终版烧录，但尚待用户视觉确认；其他高采样率、多声道 FLAC 仍未测试。
- 2026-12-20 音量/循环控制版（5,616,928 B，SHA-256 `646EC4B7...`，ELF SHA-256 `AD0578AC...`）编译通过，ESP-IDF 重新配置后链接生成镜像。改动：设置页和音乐页增加音量加减（10% 步进，0-100%），音乐页增加单曲循环/列表循环；本地播放器运行时音量、Xiaozhi 语音输出音量、停止请求锁存；UI 状态增加 5 个页面动作上下文并同步按钮高亮。2026-12-20 20:50–20:51 写入 COM6 应用分区 `0x20000`，写后校验和独立回读校验通过；20 秒启动日志确认 `Loaded app from partition at offset 0x20000`、App version `421a768-dirty`、ELF SHA-256 前缀 `ad0578ac3`、`AUDIO_VOLUME percent=50` 初始化，且无 panic/重启循环；本次启动键盘未检测到。用户后续确认音量/循环功能验证成功。
- 2026-12-20 小智语音音量工具版（5,618,448 B，SHA-256 `48D9840E...`，ELF SHA-256 `8C5B9D1E...`）编译通过。MCP 工具由 7 个增至 8 个，新增 `self.audio_speaker.set_volume`（0–100，同时设置本地播放器和 Xiaozhi 音频目标并回调刷新 UI 标签）；`tab5_get_device_status` 增加当前音量字段；移除 app 层重复的 `s_audio_volume`，改为读取媒体播放器音量目标。2026-12-20 21:51–21:52 写入 COM6 应用分区 `0x20000`，写后校验和独立回读校验通过；20 秒启动日志确认 `Loaded app from partition at offset 0x20000`、App version `421a768-dirty`、ELF SHA-256 前缀 `8c5b9d1e4`、`AUDIO_VOLUME percent=50` 初始化，且无 panic/重启循环；本次启动键盘未检测到。启动窗口未打开小智会话，归档日志未采集 MCP 调用；用户随后确认本版验证成功（包括 Xiaozhi 语音调音量）。
- 列表循环在 `tab5_media_play` 的 24 KiB PSRAM 栈上新增 512 B 的下一曲路径缓冲；任务栈上限未变，未采集新的高水位。
- 尚未采集所有任务的运行时栈高水位与总空闲内部 heap；若要继续做内存优化，建议先补一次运行时快照。

## 5. 后续内存优化候选

待后续整体评估，不在本次改动中实施：

1. 加一个临时或调试模式下的运行时快照：`uxTaskGetStackHighWaterMark`、`vTaskList`、`heap_caps_get_free_size` / 最大连续块，先找真实峰值再调整。
2. 评估将媒体扫描、硬件探测等按需内部栈任务迁到 PSRAM；小智 worker/网络服务任务不建议直接迁移，需先测网络/TLS 行为。
3. 评估 LVGL 初始 64 KB 内部堆：是否可以用只由 PSRAM 组成的 LVGL 池，或缩小初始内部池；改动前需要验证 LVGL 启动、触摸与绘制路径。
4. 上传期间会持有共享文件系统互斥锁并暂停本地播放；需要实测上传、Xiaozhi、播放和扫描并发时的内部 heap、lwIP socket 与 SD 余量。若目录继续增大，可评估将 1024 项目录进一步改成 SD 索引或按当前上限截断。
5. `s_udp_task_stack` 8 KB 静态内部栈：可研究 `CONFIG_XIAOZHI_AUDIO_TASK_ALLOC_STATIC=n` 加 PSRAM 栈的可行性和回归风险。
6. 对机器人快速连点增加合并/保护，避免无界并发创建 4 KB PSRAM 任务。
7. 做一次大目录压力测试：1000 项左右、快速翻页、扫描/播放/上传并发，确认 512 KB LVGL PSRAM pool、动态目录和 HTTP 任务余量足够。
8. App 分区余量已降到约 10.7%：若后续 Flash 空间不足，可评估压缩 LVGL 字体、只保留 GB2312 一级字库，或按卡内实际文件名生成更小的子集；本次新增的 30,464 B A8 图标也可压缩或改用更小的 mask。
9. 图片全屏二次放大问题已在 2026-12-20 改为保留 1280 长边（最大 1280×1280 解码框）；极宽全景仍可能被 aspect-fill 放大，JPEG 解码仍是软件全分辨率路径。后续可评估硬件 JPEG/缩放解码来改善旧大图的 CPU 开销；FLAC 如仍失败，先记录该文件的声道/位深/采样率和日志。

---

说明：本文件是内存盘点与后续优化依据；固件任务栈、组件配置和静态数据会随代码变化，改动后需要更新本表并重新核对镜像大小。
