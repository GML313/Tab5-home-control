# Tab5 HMI 任务与内存盘点

- 盘点日期：2026-12-16
- 对应工作区：改动已提交（镜像构建时应用版本为 `82c7aa3-dirty`，基于 `82c7aa3` 加当时未提交改动）
- 对应镜像：`tab5_native_hmi.bin`，5,536,224 B，SHA-256 `0A089D2BE8645FAA37A0D21913DF379C648B463E680D85900383FEACBF3803CC`（图片全屏长边对齐改进版，2026-12-16 已烧录到 COM6 并通过回读校验与启动日志确认；长边旋转、全屏显示与点击返回预览已由用户实机确认）
- 主要依据：源码、`sdkconfig`、当前 ELF 符号/段大小；不是全任务运行期峰值快照

> 统计口径
>
> - 下表的“栈大小”是 FreeRTOS 创建任务时配置的栈字节数，不是任务运行期高水位。
> - `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM)` 只把任务栈放到 PSRAM；任务控制块 TCB、队列、信号量等仍在内部 RAM。
> - 本工程直接创建的任务全部列出；组件/系统任务只列出当前可确认的主要项。MQTT/TLS、ESP-Hosted RPC/Wi-Fi 内部线程等还会按运行状态增加，完整运行时清单需要在固件里加一次性 `vTaskList` 诊断。
> - 运行时动态分配的 LVGL 对象、媒体预览像素（JPEG 解码按 1280×720 画布，最大约 1.84 MB，位于 PSRAM）、网络/TLS 缓冲不在静态表里。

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
| `tab5_media_play` | 16,384 B | PSRAM | 5 | 点击播放时创建，任务自删除；最近 OGG 播放后剩余 7,716 B |
| `tab5_hw_probe` | 6,144 B | 内部 RAM | 5 | 设置中执行硬件探测时创建，任务自删除 |
| `tab5_tonybot` | 4,096 B | PSRAM | 4 | 每次机器人按钮操作/探测时创建一个，任务自删除 |

**应用层栈合计（含任务控制块、队列等另算）：**

- 常驻内部 RAM：`4,096 + 8,192 + 12,288 + 6,144 = 30,720 B`（不含 IDF 的 `main` 任务）。
- 常驻 PSRAM：`tab5_status` = 6,144 B。
- 小智语音会话额外 PSRAM：`32,768 + 12,288 = 45,056 B`。
- 按需任务额外栈：内部 6,144 B（硬件探测）+ 8,192 B（媒体扫描）；PSRAM 16,384 B（音乐播放）+ 8,192 B（小智页音乐目录扫描）+ 每个机器人任务 4,096 B。

创建位置：

- [app_main.c](../main/app_main.c)
- [tab5_network_probe.c](../main/network/tab5_network_probe.c)
- [tab5_xiaozhi_service.c](../main/xiaozhi/tab5_xiaozhi_service.c)
- [tab5_xiaozhi_audio.c](../main/audio/tab5_xiaozhi_audio.c)
- [tab5_tonybot_service.c](../main/robot/tab5_tonybot_service.c)
- [usb_storage.c](../main/storage/usb_storage.c)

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
| IDF 基础任务 | idle×2 1,536 B；Tmr Svc 2,048 B；esp_timer 3,584 B；esp_event 2,304 B；IPC 1,024 B；lwIP tcpip 3,072 B；main 3,584 B | 内部 RAM | 由 `sdkconfig` 配置，部分按需启动 |

未逐项展开：MQTT/TLS、部分 ESP-Hosted 内部线程、Wi-Fi/OTA/HTTP 等组件任务。它们由库在特定功能启用时创建，数量随状态变化。

## 3. 非任务内存占用

| 项目 | 大小 | 位置 |
|---|---:|---|
| LVGL 初始堆（`work_mem_int.4`） | 65,536 B | 内部 RAM |
| LVGL 额外 8 个 PSRAM pool | 524,288 B | PSRAM |
| 媒体扫描结果数组 | 16,520 B | 内部 RAM |
| 媒体扫描缓存 | 16,520 B | 内部 RAM |
| 媒体 UI 文本缓存 | 8,192 B | 内部 RAM |
| 媒体 UI 项数组 | 256 B | 内部 RAM |
| `s_shell` 全局 UI 状态 | 9,056 B | 内部 RAM |
| `s_audio_block` | 9,600 B | 内部 RAM |
| `s_wav_block` | 4,800 B | 内部 RAM |
| `s_udp_task_stack`（小智 UDP 静态栈） | 8,192 B | 内部 RAM（`.bss`） |
| 语音点歌状态（标题/待播路径/标志） | 约 800 B | 内部 RAM（`.bss`） |
| 当前 ELF 静态段 `.iram0.text` | 88,552 B | 内部 RAM |
| 当前 ELF 静态段 `.dram0.data` | 16,642 B | 内部 RAM |
| 当前 ELF 静态段 `.dram0.bss` | 57,496 B | 内部 RAM |
| 当前 ELF 静态段 `.dram1.bss` | 101,096 B | 内部 RAM |

Flash：

- 固件镜像：5,536,224 B（长边对齐改进版）。
- App 分区：6 MB，剩余 755,232 B（约 12%）。
- `.flash.text` 2,000,914 B，`.flash.rodata` 3,429,188 B。
- 28 px 字体位图占约 2,423,010 B（含 GB2312 全字库），22 px 字体位图约 79,274 B。

PSRAM 总容量：32 MB。PSRAM 目前主要由 LVGL heap、小智音频任务栈、媒体播放任务栈、状态任务栈、JPEG 解码像素缓冲（当前最多 1,843,200 B）等占用。

## 4. 已实测项与结论

- 媒体列表扫描曾因 LVGL 64 KB 内部堆耗尽而崩溃；增加 8 × 64 KB PSRAM pool 后，14 个媒体文件（13 行音乐）测试通过。
- 32 项媒体上限尚未做满容量压力测试；后续若增加文件数，应先验证 32 行 UI 对象创建。
- OGG/Opus 播放任务已从 6 KB 内部栈改为 16 KB PSRAM 栈；实测播放成功后剩余 7,716 B 栈，崩溃问题已解决。
- 当前内部 RAM 最大的单一自定义静态块仍是 LVGL 的 64 KB 初始堆。
- 当前最大的自定义常驻内部任务栈为小智 worker（12 KB）和网络服务（8 KB）；媒体扫描为按需任务。
- 机器人操作每次创建 4 KB PSRAM 任务，快速连点可能短暂并发多个任务。
- 小智本地音乐链路（7 个 MCP 工具、播放中暂停/语音回合结束后续播、退出小智页停止）已由用户在 2026-12-16 实机测试并确认需求达到；中文字体显示也已一并验证。
- 图片页全屏查看首版（5,535,728 B）和长边对齐改进版（5,536,224 B）均已编译通过（无编译警告），并先后写入 COM6 的 `ota_0`；两版均通过 `verify-flash` 回读校验，启动日志分别确认全屏层布局初始化和长边对齐全屏层初始化。长边对齐改进版已于 2026-12-16 烧录，用户实机确认全屏显示时图片长边与屏幕长边一致，且再次点击可返回预览。解码缓冲由 782×294（约 0.46 MB）提高到最多 1280×720（约 1.84 MB），全部在 PSRAM。
- 28 px 字体扩到 GB2312 全字库后，App 分区剩余约 12%；这是当前版本需要关注的 Flash 余量。
- 尚未采集所有任务的运行时栈高水位与总空闲内部 heap；若要继续做内存优化，建议先补一次运行时快照。

## 5. 后续内存优化候选

待后续整体评估，不在本次改动中实施：

1. 加一个临时或调试模式下的运行时快照：`uxTaskGetStackHighWaterMark`、`vTaskList`、`heap_caps_get_free_size` / 最大连续块，先找真实峰值再调整。
2. 评估将媒体扫描、硬件探测等按需内部栈任务迁到 PSRAM；小智 worker/网络服务任务不建议直接迁移，需先测网络/TLS 行为。
3. 评估 LVGL 初始 64 KB 内部堆：是否可以用只由 PSRAM 组成的 LVGL 池，或缩小初始内部池；改动前需要验证 LVGL 启动、触摸与绘制路径。
4. 媒体静态数组约 33 KB 内部 RAM：可评估改成动态分配、放 PSRAM 或缩小最大条目数，但要与 32 项扫描上限一起考虑。
5. `s_udp_task_stack` 8 KB 静态内部栈：可研究 `CONFIG_XIAOZHI_AUDIO_TASK_ALLOC_STATIC=n` 加 PSRAM 栈的可行性和回归风险。
6. 对机器人快速连点增加合并/保护，避免无界并发创建 4 KB PSRAM 任务。
7. 做一次 32 个媒体条目的扫描、显示、播放压力测试，确认 512 KB LVGL PSRAM pool 足够。
8. App 分区余量已降到约 12%：若后续 Flash 空间不足，可评估压缩 LVGL 字体、只保留 GB2312 一级字库，或按卡内实际文件名生成更小的子集。

---

说明：本文件是内存盘点与后续优化依据；固件任务栈、组件配置和静态数据会随代码变化，改动后需要更新本表并重新核对镜像大小。
