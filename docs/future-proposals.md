# SY-RTOS Hi-Fi MP3 Player — 后续需求提案与硬件挖潜清单

> 基线版本：`v1.5.0-sec3`（`main` @ `c354023`）  
> 目标硬件：STM32F746G-Discovery（STM32F746NG @ 216 MHz，`--fpu=None`，零 C 堆）

目前仓库里只有历史阶段性的 roadmap 与单功能 spec（如 [2026-11-28-roadmap-and-phase1-design.md](superpowers/specs/2026-11-28-roadmap-and-phase1-design.md)、[2026-12-04-ui-ux-roadmap-design.md](superpowers/specs/2026-12-04-ui-ux-roadmap-design.md)），**此前没有统一的“后续需求提案（Future Proposals）”文档**。本文档用于集中沉淀 `v1.5.0-sec3` 之后所有可继续推进的方向，后续挑选任意一项即可直接走 spec → plan → 实施流程。

---

## 1. 当前资源基线与硬约束（`v1.5.0-sec3`）

取自 `iar/Secure/List/SY-RTOS-MP3Player.map` 与实机 `GET /api/stats`：

| 资源 | 总容量 | 剩余 | 备注 |
| :--- | ---: | ---: | :--- |
| Active Flash (`A0 + P1`) | `785,408 B` | **`7,903 B`** | **当前最大瓶颈** |
| Internal RAM (`P3`: DTCM + SRAM1) | `307,200 B` | **`2,230 B`** | SRAM1 连续可用 `2,224 B` |
| `.dma` 非缓存区 | `16,384 B` | **`2,752 B`** | SD / Audio / ETH DMA 描述符共享 |
| `.sdram` | `8,388,608 B` | **`107,748 B`** | 门限 `>= 102,400 B` |
| Web UI Gzip | `14,336 B` | **`1,202 B`** | 已用 `13,134 B` |

> **关键结论**：在继续引入新功能（尤其是 Track A / Track B 中较大的功能）之前，**强烈建议先完成 Track 0 的 Flash / SRAM 瘦身**。

---

## 2. 硬件外设利用现状总览

| 外设 / 接口 | 状态 | 当前用途 |
| :--- | :---: | :--- |
| Cortex-M7 @ 216 MHz (`--fpu=None`) | ✅ 已满载 | RTOS + 定点多格式解码 + 网络协议栈 |
| SDMMC1 DMA (microSD) | ✅ 已用 | FatFs RW、音频读取、Phase 4 上传/删歌、USB MSC |
| QSPI 16 MiB Flash | ✅ 已用 | CJK24 XIP 字库、SBSFU OTA 暂存、防回滚与配置日志 |
| SDRAM 8 MiB | ✅ 已用 | 双 RGB565 帧缓冲、解码器联合体、抖动环、UI 缓存 |
| LTDC + DMA2D + FT5336 触控 | ✅ 已用 | 480×272 180° 界面、HUD 浮层、Ambient 模式、手势 |
| SAI2_A DMA → WM8994 输出 | ✅ 已用 | HP / Spk / Both 输出 + 5 段硬件 EQ |
| LAN8742A RMII 100M Ethernet | ✅ 已用 | HTTP / WebSocket / UDP `4010` / TCP `2323` / mDNS / OTA |
| LSE 32.768 kHz RTC + BKP0R/1R | ✅ 已用 | SNTP 对时、断电/暖重启保持、音乐闹钟 |
| BKPSRAM 4 KiB | ✅ 已用 | 5 秒断点续播持久化 |
| USB OTG FS (`CN13`) | ✅ 已用 | USB 2.0 MSC 读卡器模式 |
| USART1 VCP (`COM5`) | ✅ 已用 | 遥测输出与 CLI 命令 |
| User Button (`PI11`) | ✅ 已用 | 单击播停、双击切歌、长按开关背光 |
| **双数字麦克风 (`MP34DT01` → WM8994 / `SAI2_B`)** | ⬜ **空闲** | 唯一完全未用的板载音频输入硬件 |
| **WM8994 `Line-In` (`CN9`)** | ⬜ **空闲** | 外部模拟线路输入 |
| **S/PDIFRX 同轴数字输入 (`CN12`)** | ⬜ **空闲** | 数字同轴音频输入 |
| **背光亮度调光 (`PK3` / 定时器)** | ⬜ **仅开关** | 尚未支持无级调光 / 夜间自动暗屏 |

---

## 3. 候选开发方向（Proposals）

### Track 0 · 资源瘦身（前置推荐）
- **目标**：在不裁剪核心功能的前提下，为后续新特性腾出 **30–60 KiB Flash** 与更多 SRAM1 余量。
- **思路**：
  - 审计 `.map` 中体积最大的 `.c` 文件与只读表，将非热点模块切换为 `-Ohz`（`CCOptStrategy=1`）。
  - 排查并合并重复的字符串格式化/调试文案（尤其是 `uart_cmd.c` / `net_service.c` / `player_ui.c`）。
  - 检查 Web UI（当前 `13,134 / 14,336 B` gzip）是否可通过精简内联 CSS/JS 腾出空间。
- **收益**：解除 `7.9 KiB` Flash 紧箍咒，让后续功能开发不必逐字节抠空间。

---

### Track A · 尚未利用的硬件外设

#### A1. 板载双数字麦克风（`MP34DT01` → WM8994 / `SAI2_B`）
- **价值**：板子上唯一完全空闲的高可玩性音频硬件。
- **子方向**：
  1. **WAV 录音机 / 语音备忘录**：复用 Phase 4 的 FatFs RW 与 `sd_diskio_write_blocks()` DMA，直接录为 `16-bit / 16 kHz 或 44.1 kHz` WAV 存入 SD 卡，并支持在板端/Web UI 回放与删除。
  2. **实时环境声压计 / 拍手控制**：在 Ambient 模式下显示实时环境分贝曲线；可选双拍手触发播放/暂停或切歌。
  3. **局域网对讲 / 网络麦克风**：复用现有 UDP / WebSocket 通道，反向将麦克风 PCM 推流到 PC。
- **主要风险 / 约束**：需确认 `SAI2_B` 与 `SAI2_A` 的时钟共享关系及 `.dma` 区剩余（`2,752 B`）是否足够放置 RX DMA ping-pong 缓冲。

#### A2. WM8994 `Line-In` 线路输入（`CN9`）
- **功能**：将外部模拟音源接入 `CN9`，直通 WM8994 5 段硬件 EQ、板载实时频谱/VU 表，或配合 FatFs RW 内录为 WAV。
- **难度**：低–中（主要在 WM8994 输入路由与采样控制）。

#### A3. S/PDIFRX 同轴数字输入（`CN12`）
- **功能**：把板子变成一台带频谱屏与硬件 EQ 的 **S/PDIF 同轴数字 DAC**。
- **难度**：高（需要外接同轴电平匹配/转换电路测试，硬件门槛高于纯板载功能）。

#### A4. 背光无级调光 / 夜间自动暗屏
- **功能**：支持亮度滑块、Ambient 夜间自动降亮、音乐闹钟响起时屏幕渐亮。
- **前置确认**：需核对原理图上 `LCD_BL_CTRL`（`PK3`）是否可复用硬件 PWM 定时器或需要软件/外部控制。

---

### Track B · Hi-Fi 播放与曲库体验打磨

#### B1. Gapless 无缝衔接播放
- **价值**：对于演唱会 Live 专辑（如《既然青春留不住》）、古典乐或 DJ Mix 提升极大，消除曲间静音断层。
- **思路**：在当前曲目剩余少量帧时提前预开下一首解码上下文/缓冲，或在 `player_reader_task` 中预读下一曲头信息。
- **约束**：`.sdram` 解码器联合体目前是单实例互斥复用，需评估是做同格式双缓冲还是提前切换边界优化。

#### B2. `.m3u` / `.m3u8` 歌单真实编辑
- **价值**：目前 `Lists` 标签页仅支持浏览，Phase 4 已经开启了 FatFs RW，天然支持在板端和 Web UI **新建歌单、添加/移除曲目、删除歌单**。
- **难度**：低–中，Flash 开销可控，复用 `player_sd_rw_begin/end()` 独占锁即可。

#### B3. ReplayGain 响度均衡 / Crossfade 淡入淡出
- **ReplayGain**：解析 FLAC/MP3/M4A 元数据中的 `REPLAYGAIN_TRACK_GAIN` 标签，用纯定点增益缩放消除不同专辑音量忽大忽小。
- **Crossfade**：切歌时做软件线性/等功率淡出淡入（可与音量控制复用定点乘法路径）。

---

### Track C · 已知小瑕疵与细节修复（低成本、随时可做）

- [x] **Audio 抽屉文字遮挡**：在 `lvgl-audio.png` 中，`Out` 行的格式环略微遮挡左侧 `M4A 44.1 kHz` / `FLAC 44.1 kHz` 文本（显示成 `I4A` / `.AC`），需要微调布局坐标或宽度。
- [x] **待停播态格式字段显示**：停止在 `.m4a` 书签上时，`/api/status` 返回的 `format` 字段偶发仍显示为 `mp3`（已有固件行为，可在 `app/net_service.c` 或 `player.c` 对齐当前书签格式）。
- [x] **README 截图小幅完善**：
  - [x] 补抓左下角为绿色 `• Playing` 的 `docs/images/lvgl-now.png` 与修复后的 `docs/images/lvgl-audio.png`。
  - [x] 补抓 Web UI `Library` 页向下滚动展示 SD 上传卡片的 `docs/images/webui-library-upload.png`。

---

## 4. 推荐推进顺序

1. **顺手修（极低成本）**：Track C 中的 `Audio` 抽屉文字遮挡 + 待机 `format` 字段显示。
2. **先松绑（前置必要）**：Track 0 Flash / SRAM 瘦身（目标腾出 `>= 30 KiB` Flash）。
3. **体验提升最明显**：**B2 `.m3u` 歌单真编辑** → **B1 Gapless 无缝播放**。
4. **硬件挖潜最有意思**：**A1 双数字麦克风（先做 WAV 录音机，再做环境声压计 / LAN 推流）**。
5. **按兴趣选做**：A2 Line-In、B3 ReplayGain/Crossfade、A4 背光调光、A3 S/PDIFRX。

---

> 提示：选定任意一项准备开工时，可在对话中直接说明编号（例如 `做 Track 0 瘦身` 或 `做 A1 麦克风录音`），并配合 `/brainstorming` / `/plan` 产出正式设计 spec 与实施计划。
