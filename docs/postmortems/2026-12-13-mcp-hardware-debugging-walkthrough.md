# 基于 `serialbot` MCP 与 `mcu-debug` MCP 的 STM32 实机调试实战全记录

- **日期**：2026-12-13
- **关联复盘**：[2026-12-13-flac-24bit-metadata-deadline.md](./2026-12-13-flac-24bit-metadata-deadline.md)
- **硬件目标**：STM32F746G-Discovery（Cortex-M7 @ 216 MHz，SY-RTOS，ST-LINK V2J48M35）
- **固件分支**：`fix/flac-24bit-metadata-deadline`
- **参考技能**：[.github/skills/debugging-stm32-hardware/SKILL.md](../../.github/skills/debugging-stm32-hardware/SKILL.md)

---

## 1. 概述：为什么要把两个 MCP 组合起来用

在排查 `0:/Uu - 那女孩对我说 (完整版).flac` 无法播放的问题时，最终能够把 **3 个相互叠加的深层根因**（读卡任务同步读 680 KB PNG 封面阻塞、`SY-RTOS-MP3Player.ewp` 缺少 `CCAllowList` 且误配 `-Ohz`、初始 `seek` 清零 `stream_frame_fill_target`）一次性挖透并完成实机闭环验证，关键在于合理拆分了 **`serialbot` MCP** 与 **`mcu-debug` MCP** 的职责：

| 维度 | `serialbot` MCP（串口控制与遥测平面） | `mcu-debug` MCP（SWD 符号级调试平面） |
| --- | --- | --- |
| **物理通道** | ST-LINK Virtual COM Port（`COM5`，`115200 8N1`，会话 `s1`） | ST-LINK SWD（探针 `066AFF505252836687061318`，配置档 `stm32f746ng-disco`） |
| **侵入性** | **零侵入**（不暂停 CPU，不干扰 SAI 音频 DMA 与 LTDC VSYNC） | **短时侵入**（`attach_and_halt` 冻结内核数秒后立即 `detach(resume)`） |
| **擅长任务** | 发播放/seek/查询指令、读取每秒遥测、制造对照工况、分段零故障正则审计 | 校验板载 Flash 与本地 ELF 逐字节一致、按 C 变量名直接读未打印到串口的双缓冲/状态机 RAM |
| **局限性** | 只能看到固件主动打印的汇总字段，看不到内部私有结构体和未提交缓冲区 | 长时间挂载 halt 会饿死音频 DMA 造成伪 `underrun=1`，且会占用 ST-LINK 阻塞烧录 |

整体协作流程如下：

```text
[阶段 1] serialbot 只读探查：查 status 与故障遥测 ──▶ 锁定 DEADLINE/READ:1 + refill_us 偏高
                         │
                         ▼
[阶段 2] mcu-debug 短会话取证：attach ─▶ load_symbols ─▶ verify_flash ─▶ 读双缓冲 RAM ─▶ detach
                         │   └─▶ 证实 track_metadata[1] 已写入 680 KB PNG，根因 1 坐实
                         ▼
[阶段 3] serialbot 对照实验：play 75（从头） vs play 75 60000（副歌 seek）
                         │   └─▶ 挖出 DEADLINE/AUDIO_REFILL:0x80000000 ─▶ 顺藤摸瓜揪出根因 2 & 3
                         ▼
[阶段 4] 改代码 + 主机 TDD + 刷机 ──▶ serialbot log-mark 分段压测（0..EOF + 多次 seek + 1.88 Mbps 副歌）
                         │   └─▶ 40,547 条日志审计 matches=0
                         ▼
[阶段 5] serialbot stop ─▶ 第二次 mcu-debug 短会话验证 metadata_ready=true / fill_target=24576 ─▶ detach
                         │
                         ▼
[阶段 6] STM32_Programmer_CLI 硬复位 ─▶ serialbot log-mark("audit-start") ─▶ play 75 最终零故障终审
```

---

## 2. 阶段 1：只读基线发现（先看现场，不破坏现场）

### 2.1 探查串口会话与 SWD 探针
第一时间同时执行只读枚举，摸清本机硬件与租约状态：
- **`serialbot-session-list`** / **`serialbot-port-list`**：
  - 确认 `COM5`（STLink Virtual COM Port）已由 SerialBot 打开并持有会话 `s1`（`state: "open"`）。
  - 直接复用 `s1`，避免脚本或 PowerShell 直接打开 `COM5` 触发 `Access is denied`。
- **`mcu-debug-list_probes`**：
  - 确认探针 `066AFF505252836687061318`（`32F746GDISCOVERY`，固件 `V2J48M35`）在线、`authorized: true`、`max_authority: "program"`、`busy: false`（无遗留租约）。

### 2.2 串口抓取当前故障状态与遥测行
1. **查询 `status`**（使用 `serialbot-io-send_and_expect`）：
   - 发送十六进制 `73 74 61 74 75 73 0D 0A`（即 `status\r\n`），正则锚定 `\[cmd\] ok status[^\r\n]*\r\n`。
   - 返回：
     ```text
     [cmd] ok status state=ERROR gen=13 pending=0 completed=0 vol=56 mute=0 eq=flat route=hp pos_ms=264 dur_ms=280555 seekable=1 codec=flac fs=48000 lib=2/287 screen=1 usb=0 rx=81/0/0
     ```
   - 说明板子正好停留在用户刚刚复现完的故障现场（`pos_ms=264`，且 `screen=1` 亮屏）。
2. **精准读取完整遥测行**：
   - 先用 **`serialbot-log-query`**（`cursor: 1460000`, `max_bytes: 4096`, `pattern: "\[(mp3|fault|cmd|ui)\]"`）定位到最近的 `[fault]` 序号。
   - 再用 **`serialbot-io-read`**（`cursor: 1471950`, `max_bytes: 1024`）只截取末尾 1 KiB 原始字节，避开 USB CDC 1–8 字节分片造成的 JSON 体积膨胀，读出决定性线索：
     ```text
     [mp3] state=ERROR fs=48000 ch=2 br=1089000/1314750 decoded=12 played=12672 dma=11 underrun=1 sd_err=0 dec_err=0 ring_min=0 refill_us=14588 copy_us=14 clk=216000000 refill_cycles=3151081 copy_cycles=3056
     [fault] first=DEADLINE/READ:1 last=DEADLINE/READ:1 sd=0/0x0/0/0 audio=0x0/0x0 i2c=0/0x0 uart=NONE/0/0/0x0
     ```
   - 结合 [player.c](../../app/player.c) 源码立即确认：
     - `sd_err=0`、`dec_err=0`：SD 驱动和 FLAC 解码都没有报错。
     - `DEADLINE/READ:1` 的唯一触发点在 `next_pcm()`：音频任务在活跃播放中发现压缩缓冲 `ring` 为空（`ring_min=0`），等待读卡任务供数直到 DMA 剩余帧掉进保护区 `REFILL_GUARD`。
     - 同时记下一个异常信号：开篇低码率段单次 `refill_us` 就已经高达 `14,588 us`。

---

## 3. 阶段 2：第一次 `mcu-debug` 短会话——冻结现场 RAM 抓出铁证

趁板子停在 `state=ERROR`（此时音频 DMA 已经停止，halt 内核不会引入额外 `underrun`，且 `screen=1` 不会卡在空闲深睡），在阅读 [player.c](../../app/player.c) 和 [track_metadata.h](../../middleware/track_metadata.h) 确认好所有待查符号名后，**一次性**完成短 SWD 会话：

1. **`mcu-debug-attach`**：
   - 参数：`probe_id: "066AFF505252836687061318"`, `profile_id: "stm32f746ng-disco"`, `attach_mode: "attach_and_halt"`, `exit_policy: "resume"`。
   - 获得会话 `sess-adcbbce9bd8f`，核心进入 `halted` 状态。
2. **`mcu-debug-load_symbols`**：
   - 加载 `D:\repos\SY-RTOS_Mp3Player\iar\Debug\Exe\SY-RTOS-MP3Player.out`（`621,876 B`，`entry=0x08096841`）。
3. **`mcu-debug-verify_flash`**：
   - 返回 **`matched=True`、`checked_bytes=621876`**。
   - 这一步确保板载 Flash 与本地 ELF 逐字节一致，后续所有符号地址与结构体成员偏移 100% 可信。
4. **`mcu-debug-read_variable`**（全部按窄子字段读取，避开 `max_variable_children = 64` 截断）：
   - `track_path` → `0:/Uu - 那女孩对我说 (完整版).flac`
   - `active_stream_info` → `TRACK_CODEC_FLAC`, `sample_rate=48000`, `duration_ms=280555`, `bitrate_bps=1575804`, `channels=2`, `bits_per_sample=24`, `max_block_size=4608`, `total_samples=13466652`, `seekable=true`
   - `ring` → `capacity=32768`, `used=0`, `read_index=write_index=22528`
   - `stream_frame_fill_target` → `23010`；`frame_used` → `12355`；`pcm_count` → `0`；`input_used` → `0`
   - **最关键的破案读数**：
     - `metadata_ready` → `false`，`metadata_slot` → `0`
     - 按双缓冲翻转逻辑 `slot = metadata_slot ^ 1U` 读取备用槽 `track_metadata[1]`（位于 SDRAM `0xC0610998`）：
       - `track_metadata[1].picture_result` → `METADATA_READY`
       - `track_metadata[1].picture_format` → `METADATA_PNG`
       - `track_metadata[1].picture_bytes` → **`680706`**（665 KiB！）
       - `track_metadata[1].picture_width` / `picture_height` → **`640` × `640`**
       - `track_metadata[1].lyrics_result` → `LYRICS_OK`
   - **推理闭环**：仅凭串口日志无法知道“读卡任务当时究竟卡在哪里”；通过 `mcu-debug` 读出未提交槽位 `track_metadata[1]` 已经完整塞进了 680 KB PNG 封面和歌词，直接坐实了 `player_reader_task` 在 `ring` 写满后同步调用 `metadata_load()` 耗时远超 32 KiB 缓冲续航（~264 ms），等它读完返回时音频任务早已置位 `stop_requested=true`，导致 `metadata_ready` 未能翻转。
5. **`mcu-debug-detach`**：
   - 参数：`exit_policy: "resume"`，立即恢复芯片运行并释放探针。

---

## 4. 阶段 3：`serialbot` 主动对照实验——挖出隐藏的第 2、3 个根因

为了不犯“看到第一个根因就急着动手、漏掉隐藏瓶颈”的错误，继续通过 `serialbot` 做可控复现与对照实验：

1. **定位曲库索引**：
   - 串行发送 `formats`（`66 6F 72 6D 61 74 73 0D 0A`）确认共有 `flac=87`。
   - 发送 `tracks flac 0 32`（因为 ASCII `'U'` 排在 UTF-8 中文之前），再用 `serialbot-io-read` 读取分块响应并用一行 Python（`-X utf8`）拼出 `entries[].data`，拿到目标索引：`index=75 path=0:/Uu - 那女孩对我说 (完整版).flac`。
2. **实验 A：从头复现 `play 75`**：
   - 发送 `70 6C 61 79 20 37 35 0D 0A`，等待 2 秒后查询 `status` 与 `serialbot-io-read`。
   - 结果与原始现场**逐样本一致**：`pos_ms=264, decoded=12, played=12672, dma=11, ring_min=0, refill_us=14533, first=DEADLINE/READ:1`。
3. **实验 B：副歌起播对照 `play 75 60000`**：
   - 发送 `70 6C 61 79 20 37 35 20 36 30 30 30 30 0D 0A`（直接从 60 秒副歌处带初始 `seek` 起播），等 3 秒后查 `status` 并用 `serialbot-io-read` 读取遥测：
     ```text
     [cmd] ok status state=ERROR gen=15 pos_ms=60072 dur_ms=280555 codec=flac fs=48000
     [mp3] state=ERROR fs=48000 ch=2 br=1387500/1404166 decoded=5 played=3456 dma=3 underrun=1 sd_err=0 dec_err=0 ring_min=14336 refill_us=230
     [fault] first=DEADLINE/AUDIO_REFILL:-2147483648 last=DEADLINE/AUDIO_REFILL:-2147483648 audio=0x80000000/0x0
     ```
   - **这一组对照实验价值巨大**：
     - `ring_min=14336` 证明 SD 供数充足，故障已经不再是 `DEADLINE/READ:1`，而是 **`AUDIO_OUT_ERROR_LATE (0x80000000)`**（单次解码超时超过了 [audio_out.c](../../bsp/audio_out.c) 48 kHz 下 `17.33 ms` 的保护截止线）！
     - 顺着这个线索检查 [flac_stream.c](../../middleware/decoders/flac_stream.c) 与编译产物 `flac_stream.o`（`ielfdumparm` + `iarbuild -log all`），才一举挖出：
       - **根因 2**：[SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp) 的 `Decoders` 组漏配 `CCAllowList`（导致 `iccarm` 附加 7 个 `--no_*` 禁优化参数）且 `CCOptStrategy=1` 是 `-Ohz`（体积优先）而非 `-Ohs`（速度优先）。
       - **根因 3**：`flac_prepare_seek()` 在未见 `STREAMINFO` 时把 `stream_frame_fill_target` 置零，导致 4608 样本大帧每次收到 4.6 KiB 就被重复试解并丢弃 3–4 遍。

---

## 5. 阶段 4：修复刷机后——`serialbot` 全程压测与零故障审计

完成 3 项修复并在主机上通过全部 TDD 回归测试后，执行实机验证：

1. **烧录新固件**：由于此前 `mcu-debug` 已及时 detach，直接运行 `.vscode\flash.ps1` 编译、烧录（`628,024 B`）、校验并复位，无任何探针冲突。
2. **设置日志审计锚点**：
   - 等待 5 秒让开机动画与 SD 扫库完成，调用 **`serialbot-log-mark`**（`label: "flac75-test-start"`），将前面复现阶段的旧 `ERROR` 日志彻底隔离在审计窗口之外。
3. **严格串行驱动全场景压测**（每条 `serialbot-io-send_and_expect` 等上一条返回后再发下一条）：
   - `status` → `lib=2/287`（扫库完成）。
   - `ui status` → `screen=now`（确认在“正在播放”页面，确保 680 KB PNG 封面与歌词在 UI 线程真实解码渲染）。
   - `play 75` → 流畅播过 25.6 s（`pos_ms=25680`）：
     - `ring_min=18944 B`（原 `0`）
     - `refill_us=9811 us`（原 `14588 us`）
     - `dma2d=631 vsync=183`（约 `3.45 ops/frame`，DMA2D 快速路径健康）
   - `seek 60000` → 播到 `pos_ms=89136`（副歌飙升至 **1.88 Mbps**）：
     - `refill_us=10443 us`（距离 17.33 ms 红线仍有 ~40% 余量）、`ring_min=14336 B`。
   - `seek 150000` → 播 5 s 后 `seek 276000` → 自然播放到曲尾（`280,555 ms`），零报错自动切到下一首（`gen=2`）。
   - `play 75 60000`（原 `dma=3` 必崩用例）→ 顺畅播到 `pos_ms=104280`：
     - `br=1182750/1882333`, `refill_us=10508 us`, `ring_min=9728 B`, `reader=1672/16384`（栈水位仅增 48 B），`ui=8176/16384`（剩余 50%）。
4. **整段窗口零故障正则审计**：
   - 调用 **`serialbot-log-query`**（`after_marker: "flac75-test-start"`, `max_bytes: 4096`），使用标准故障正则：
     ```text
     state=ERROR|dec_err=[1-9]|sd_err=[1-9]|underrun=[1-9]|first=[^N]|first=N[^O]|frames=[0-9]+ fault=[1-9]|assert=[^-]|fatal_uart_err=[1-9]
     ```
   - 扫描全部 `40,547` 条 / `227,786 B` 接收日志，返回 **`matches: 0`**。

---

## 6. 阶段 5：第二次 `mcu-debug` 短会话验真 + 脱离探针后的干净终审

1. **先停播再连 SWD**：
   - 先通过 `serialbot-io-send_and_expect` 发送 `stop`（`73 74 6F 70 0D 0A`），防止 halt CPU 暂停 SAI DMA 填充造成人为 `underrun=1`。
2. **SWD 符号验真**：
   - `mcu-debug-attach`（`attach_and_halt`, `resume` → `sess-6db37c8e73a6`）
   - `mcu-debug-load_symbols`（新 ELF `628,024 B`）
   - `mcu-debug-verify_flash` → **`matched=True`**
   - `mcu-debug-read_variable` 逐项确认修复在硬件 RAM 中真正生效：
     - `metadata_ready = true`、`metadata_slot = 1`
     - `track_metadata[1].picture_bytes = 680706`、`picture_result = METADATA_READY`、`lyrics_result = LYRICS_OK`
     - `stream_frame_fill_target = 24576`（证实 `play 75 60000` 初始 seek 后不再清零）
   - 立即 `mcu-debug-detach(resume)`，再调用 `mcu-debug-list_probes` 复核 **`busy: false`**。
3. **硬复位 + 最终零故障审计**：
   - 因 `ST-LINK_gdbserver` 在 SY-RTOS `__WFI()` 下不支持 `monitor reset halt`（会报 `Rcmd: 05`），在探针完全释放后执行：
     ```powershell
     & "C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe" -c port=SWD -rst
     ```
   - 复位等待 5 秒后打上最终锚点 `serialbot-log-mark(label="audit-start")` → `status`（`lib=2/287`）→ `play 75` → 播至 `pos_ms=29112` → `serialbot-log-query(after_marker="audit-start")` 再次确认 **`matches: 0`**（5,953 条 / 33,968 B 接收日志零异常）。

---

## 7. 可复用的实战规范与避坑清单

1. **先用 `serialbot` 定位和做对照实验，再用 `mcu-debug` 定格取证**：不要一上来就 halt 芯片，先靠串口遥测确认错误类型、复现步骤和对照现象，再带着明确的变量清单连 SWD 一次性读完。
2. **SWD 短会话铁律**：`串口 stop` → `attach_and_halt` → `load_symbols` → `verify_flash (matched=True)` → 只读窄子字段 → 立刻 `detach(resume)` → `list_probes` 确认 `busy: false`。永远不在长跑播放期间挂着 SWD，也绝不跳过 `verify_flash`。
3. **串口交互铁律**：所有 `serialbot-io-send_and_expect` 严格串行发送（避免并发正则 waiter 抢同一个 `seq`）；指令统一用带 `0D 0A` 结尾的 `hex`；每轮测试前用 `serialbot-log-mark` 切干净审计窗口，结束时用 `serialbot-log-query(after_marker=...)` 做零故障统计。
4. **控制 `serialbot-io-read` 的 `max_bytes`**：USB CDC 按 1–8 字节分块会使 JSON 膨胀约 15 倍；单帧遥测取 `512–1024 B` 即可，遇到列表输出（如 `tracks`）落盘后用 `python -X utf8` 拼接 `entries[].data`（`kind == "rx"`）。
5. **复位方式**：需要整板硬复位时，先确保 `mcu-debug` 已 detach，再用 `STM32_Programmer_CLI.exe -c port=SWD -rst`（不要调用容易超时/报 `Rcmd: 05` 的 `mcu-debug-reset`）。
