<div align="center">

# SY-RTOS Hi-Fi MP3 Player

**基于 STM32F746G-Discovery 与 [SY-RTOS](https://github.com/cyang812/SY-RTOS) 的零堆、纯整型、可安全联网 OTA 的 Hi-Fi 音频播放器**

[简体中文](README.md) · [English](README_EN.md)

[![MCU](https://img.shields.io/badge/MCU-STM32F746NG%20%7C%20216MHz-03234B?style=flat-square)](#硬件与系统架构)
[![FPU](https://img.shields.io/badge/FPU-None%20%28Integer%20Only%29-2E7D32?style=flat-square)](#核心特性)
[![Heap](https://img.shields.io/badge/C%20Heap-0%20B-2E7D32?style=flat-square)](#内存与实时性预算v150-sec3)
[![Firmware](https://img.shields.io/badge/Firmware-v1.5.0--sec3%20%28SBSFU%29-1565C0?style=flat-square)](#sbsfu-安全启动与-ota-升级)
[![Host Tests](https://img.shields.io/badge/Host%20Tests-71%2F71%20Debug%20%26%20Release-43A047?style=flat-square)](#构建测试与烧录)

<br/>

<img src="docs/images/lvgl-tour.gif" alt="SY-RTOS MP3 Player On-Board LVGL UI Tour" width="600"/>

*实时运行于 STM32F746G-Discovery 板载 4.3" LCD（`480×272 RGB565`，`v1.5.0-sec3`）的 LVGL 触控界面实机帧缓冲抓拍（《水星记》— 郭顶，FLAC 44.1 kHz）*

</div>

---

## 核心特性

这是一套完全在 **无 FPU（`--fpu=None`）、零 C 动态堆、纯 C11 整型/定点** 约束下跑满 STM32F746G-Discovery 外设的播放器固件，当前已合并至 `v1.5.0-sec3`：

### 1. 多格式 Hi-Fi 音频解码（零堆、定点）
所有解码器共享 `.sdram` 联合体（`98,816 B`），通过 **SDMMC1 DMA → FatFs → 32 KiB 缓冲环 → 解码器 → SAI2 DMA → WM8994** 稳定输出 `32 / 44.1 / 48 kHz` 16-bit 立体声：

| 格式 | 支持范围 | 封面 / 元数据 / Seek |
| :--- | :--- | :--- |
| **MP3** | MPEG-1/2/2.5 Layer III（8–48 kHz，单/双声道，CBR/VBR，定点 Helix） | ID3v2/v1、APIC 封面、Xing/VBRI/CBR Seek |
| **FLAC** | RFC 9639 纯整型子集（44.1/48 kHz，8/16/24-bit，CRC-8/16，块 ≤ 4,608） | `PICTURE` 封面、Vorbis Comment、帧同步 Seek |
| **M4A (ALAC / AAC-LC)** | ALAC（无损，含 24-bit）与 Helix 定点 AAC-LC（立体声/单声道） | `moov`/`meta`/`covr` 封面、样本级 Seek |
| **APE** | Monkey's Audio 无损（纯整型解码） | 标签、Seek |
| **WAV / WAV Ext** | 8/16/24/32-bit PCM、EXTENSIBLE、G.711 A-law/μ-law、IMA ADPCM（`<32 kHz` 支持 2x/4x 上采样） | RIFF `ID3 ` 标签、精确 Seek |
| **AIFF / AIFC** | 8/16/24/32-bit PCM（`NONE`/`sowt`）、A-law/μ-law | 内嵌 `ID3 ` / `id3 ` 封面与标签 |

### 2. 触控 Hi-Fi 界面、Ambient 床头时钟与音乐闹钟
- **4.3" LCD + DMA2D 硬件加速 + VSYNC 防撕裂**：双 RGB565 帧缓冲（180° 固定安装旋转）、LTDC Layer 1 HUD 音量浮层、LVGL 惯性滚动曲库（`All` / `Folders` / `Lists` / `Favs` 四视图 + 右侧 `# / A..Z` 快跳栏 + 格式筛选）。
- **专辑封面与同步歌词**：支持 JPEG（≤ 2048×2048）/ PNG（≤ 672×672）内嵌封面（≤ 1.25 MiB）与 UTF-8 `.lrc` 同步歌词（外挂或内嵌 `USLT`），QSPI XIP 托管 `CJK24` 中英文字库。
- **三个上层交互抽屉（Curtains）**：
  - `Vis`：定点 12 段峰值频谱 `Bars`、`Mirror` 镜像、`Scope` 示波器、双指针 `VU` 表
  - `Audio`：WM8994 硬件 5 段 EQ（预设 + 单调三次 Hermite 拖拽曲线）、平衡、睡眠定时、`HP` / `Spk` / `Both` 输出切换
  - `Lyrics`：3 行高亮 `.lrc` 歌词，支持点击跳转与时间偏移微调
- **Ambient 床头时钟 & 音乐闹钟**：点击封面或自动休眠进入全屏 Ambient 模式（播放态角落时钟 / 待机圆角 7 段数码管大时钟），内置由 **32.768 kHz LSE RTC + `BKP0R/BKP1R` 暖重启保持** 驱动的渐入音乐闹钟（支持 `Snooze` +5 分钟再响、`Dismiss` 与远端 `STOP` 自动解除）。
- **混合持久化 & 实体按键**：`4 KiB` BKPSRAM 存 5 s 断点，`8 KiB` QSPI 双扇区日志存音量、EQ、收藏、闹钟与时区；蓝键（`PI11`）支持单击播放/暂停、双击切歌、长按 ≥ 600 ms 开关背光。
- **USB 读卡器模式**：停播状态下可从 `CN13`（USB OTG FS）枚举为标准 USB 2.0 MSC U 盘，退出后自动重扫曲库。

### 3. 100 Mbps 以太网、Web 控制台与远程 CLI（零堆自研协议栈）
- **自研零堆 IPv4 协议栈**（`LAN8742A` RMII）：ARP / ICMP / UDP / DHCP（含 Opt 6/42 DNS 与 NTP）/ mDNS（`http://mp3player.local/`）/ TCP（5 槽位动态复用）/ HTTP / WebSocket。
- **5 标签页嵌入式 Web UI**（gzip 后仅 `13,134 B`，单页内嵌于 Flash）：
  - **Now**：远程播放控制、Seek、音量/静音、EQ、路由、屏幕开关、播放模式
  - **Library**：实时分页检索/筛选/收藏 + **SD 卡剩余空间 + 拖拽多文件流式上传 + 单曲删除 + 自动重扫**
  - **Stream**：UDP `4010` 开关、浏览器直连 WebSocket 投屏、HTTP/ICY 网络电台 URL 与预设
  - **Console**：网页增量控制台（`GET/POST /api/console`），免插串口线调试
  - **System**：SNTP/手动时间与时区、音乐闹钟配置、**100M LAN 拖拽 OTA 升级**、实时任务栈与错误统计
- **双通道远程控制台**：除网页控制台外，提供原生 **TCP `2323`** 串口镜像控制台（支持 Telnet IAC 过滤、防僵尸连接抢占与 `CLOSE_WAIT` 立即释放）。

### 4. 三源统一局域网音频接收器（Phase 3）
| 音频源 | 协议 / 端口 | 特点 |
| :--- | :--- | :--- |
| **PC 无损网络 DAC** | UDP `4010`（`SYNA` v1） | `32/44.1/48 kHz` 16-bit LE 立体声，64 KiB 零新增 SDRAM 抖动环（PLC + ±1 帧漂移校正），配套 [lan_dac_sender.py](tools/net/lan_dac_sender.py)（支持 `--tone` / `--file` / Windows `--loopback`） |
| **浏览器直连投屏** | `ws://mp3player.local/ws/audio` | RFC 6455，手机/电脑浏览器免装客户端解码重采样并受 TCP `rx_window` 背压保护直推 PCM |
| **HTTP/ICY 网络电台** | 出站 HTTP/1.0 / `ICY 200` | 共享 5 槽位 TCP 池与 DNS，支持 `icy-metaint` 实时分离歌名、chunked、301/302 跳转、48 kHz WAV 拉流与非致命重缓冲（拒绝 `https://`） |

**音源优先级仲裁**：`LAN OTA / USB MSC > 音乐闹钟 (RINGING) > SD 上传/删除 > 显式 SD / WS / 电台 (后发抢占) > 自动接收 UDP 4010`。

### 5. 浏览器直传 SD 卡传歌与曲库管理（Phase 4）
- 基于已开启读写的 FatFs（`_FS_READONLY 0`、`_FS_MINIMIZE 0`）与现有 `sd_diskio_write_blocks()` DMA 通道，**复用 `track_reader.c` 静态 `FATFS`/`FIL`（零新增文件缓冲区）**。
- `POST /api/upload?path=...&rescan=1` 流式写入 `.part` 临时文件，`f_sync` + `f_close` + `f_rename` 原子落盘；断连（含 `CLOSE_WAIT` 对端异常 `FIN`）、大小不符或写满（`507`）立即清理 `.part` 并释放独占 SD 锁。
- 绕过 `128 B` 查询上限直接切片解析原始 query，**原生支持长中文 UTF-8 文件名**；白名单后缀 `.mp3/.wav/.aif/.aiff/.flac/.m4a/.ape/.lrc/.jpg/.jpeg/.png`，严防 `..` 路径穿越。
- `POST /api/sd/delete {"index":N}` 按曲库索引安全删除单曲并自动重扫；`GET /api/sd` 惰性缓存剩余/总容量（绝不打断播放）。

### 6. SBSFU 安全启动与 100M LAN OTA
- 基于 ST X-CUBE-SBSFU 2.9.0（`SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`、`SFU_NO_SWAP`、`--fpu=None`），应用重定位至 `VTOR = 0x08040400`。
- 外部 QSPI 暂存（`0x90800000`）+ 完整性回执（`0x909FD000`）+ 双扇区持久化防回滚版本下限（`0x909FE000`），与 CJK 字库（`0..8 MiB`）及播放器配置日志（`0x90FFE000`）物理隔离。
- 实测 **100 Mbps LAN OTA 上传 `778,532 B` 仅需 `3.12 s`（`249.2 KB/s`）**，验签失败或低版本回滚包自动拒收并回到原固件。详见 [SBSFU 与 LAN OTA 指南](docs/guides/sbsfu-uart-update.md)。

---

## 板载 LVGL 实机截图（480×272 RGB565）

以下截图直接通过 ST-LINK SWD 从运行中的 STM32F746G-Discovery LTDC 帧缓冲抓拍，以 **《水星记》— 郭顶（FLAC 44.1 kHz）** 实时演示播放器本地触控界面的完整功能：

| Ambient · 全屏歌曲显示（封面 / 歌词 / 时钟） | Now Playing（播控主界面） | Lyrics（3 行同步歌词抽屉） |
| :---: | :---: | :---: |
| <img src="docs/images/lvgl-ambient-playing.png" alt="LVGL Full-Screen Song Display (Ambient Playing)" width="290"/> | <img src="docs/images/lvgl-now.png" alt="LVGL Now Playing" width="290"/> | <img src="docs/images/lvgl-lyrics.png" alt="LVGL Lyrics Curtain" width="290"/> |
| **Visualizer（实时频谱 + VU 表）** | **Audio & EQ（5 段均衡 / 输出路由）** | **Ambient · 待机床头时钟 / 闹钟** |
| <img src="docs/images/lvgl-vis.png" alt="LVGL Visualizer Curtain" width="290"/> | <img src="docs/images/lvgl-audio.png" alt="LVGL Audio EQ Curtain" width="290"/> | <img src="docs/images/lvgl-ambient.png" alt="LVGL Ambient Clock" width="290"/> |
| **Library · All（中文曲库浏览）** | **Library · Formats（按格式分类）** | **Library · Folders（文件夹浏览）** |
| <img src="docs/images/lvgl-library.png" alt="LVGL Library All" width="290"/> | <img src="docs/images/lvgl-formats.png" alt="LVGL Library Formats" width="290"/> | <img src="docs/images/lvgl-folders.png" alt="LVGL Library Folders" width="290"/> |

| System Stats（诊断、错误计数与任务栈水位） |
| :---: |
| <img src="docs/images/lvgl-stats.png" alt="LVGL System Stats" width="360"/> |

<details>
<summary><b>Web UI 远程控制界面（辅助功能 · 点击展开 5 标签页截图与动图）</b></summary>

<br/>

板子接入局域网后，也可通过 `http://mp3player.local/` 使用内嵌于 Flash（gzip `13,134 B`）的轻量 5 标签页 Web UI 进行远程播控、SD 传歌、网络音频串流、免串口控制台与 100M LAN OTA：

<div align="center">
<img src="docs/images/webui-tour.gif" alt="SY-RTOS MP3 Player Web UI Tour" width="640"/>
</div>

| Now Playing（远程播控） | Library（曲库检索 + SD 上传 / 删歌） |
| :---: | :---: |
| <img src="docs/images/webui-now.png" alt="Web UI Now Playing" width="380"/> | <img src="docs/images/webui-library.png" alt="Web UI Library & SD Upload" width="380"/> |
| **Stream（UDP DAC / 投屏 / 电台）** | **Console（免串口网页终端）** |
| <img src="docs/images/webui-stream.png" alt="Web UI Stream" width="380"/> | <img src="docs/images/webui-console.png" alt="Web UI Console" width="380"/> |

| System & OTA（时钟 / 闹钟 / 100M LAN OTA / 任务栈） |
| :---: |
| <img src="docs/images/webui-system.png" alt="Web UI System & OTA" width="420"/> |

</details>

---

## 硬件与系统架构

```mermaid
flowchart LR
    subgraph Storage["存储与输入"]
        SD["microSD (SDMMC1 DMA)<br/>FAT32 读写 / USB MSC"]
        QSPI["QSPI 16 MiB<br/>CJK24 字库 · OTA 暂存 · 配置日志"]
        ETH["LAN8742A RMII 100M<br/>HTTP · WS · UDP 4010 · TCP 2323"]
    end

    subgraph RTOS["SY-RTOS (STM32F746NG @ 216 MHz, --fpu=None, 0 B Heap)"]
        RDR["player_reader_task (Prio 1)<br/>FatFs / 曲库扫描 / 元数据"]
        AUD["player_audio_task (Prio 0)<br/>MP3/FLAC/M4A/APE/WAV/AIFF<br/>NET_PCM / NET_STREAM"]
        NET["status_report_task (Prio 2)<br/>网络协议栈 · OTA · SD 上传 · UART CLI"]
        UI["player_ui_task (Prio 3)<br/>LVGL · DMA2D · Ambient · 闹钟"]
    end

    subgraph Output["音频与显示输出"]
        DAC["SAI2 DMA → WM8994<br/>CN10 耳机 / CN11 喇叭"]
        LCD["LTDC 双缓冲 + FT5336 触控<br/>480×272 RGB565 (180°)"]
    end

    SD <--> RDR
    SD <-->|"独占锁 sd_rw"| NET
    QSPI <--> UI
    QSPI <-->|"OTA 暂存"| NET
    ETH <--> NET
    RDR -->|"32 KiB 缓冲环"| AUD
    NET -->|"64 KiB .sdram 抖动环"| AUD
    AUD --> DAC
    UI --> LCD
    NET <--> UI
```

---

## 内存与实时性预算（`v1.5.0-sec3`）

取自 `iar/Secure/List/SY-RTOS-MP3Player.map` 与实机 `GET /api/stats`：

| 区域 / 任务 | 总容量 | 已用 | 剩余 | 备注 |
| :--- | ---: | ---: | ---: | :--- |
| Active Flash (`A0 + P1`) | `785,408 B` | `777,505 B` | **`7,903 B`** | `.sfb = 778,532 B`（payload `777,508 B`） |
| Internal RAM (`P3`: DTCM + SRAM1) | `307,200 B` | `304,970 B` | **`2,230 B`** | SRAM1 连续可用 `2,224 B` |
| Uncached `.dma` (`P2`, SRAM2) | `16,384 B` | `13,632 B` | **`2,752 B`** | 以太网/SD/音频 DMA 缓冲 |
| External `.sdram` (`P5`) | `3,407,872 B` | `3,300,124 B` | **`107,748 B`** | 守住 `>= 102,400 B` 门禁 |
| `status_report_task` 栈 | `16,384 B` | 静态 **`7,232 B`** | 实机峰值 `3,448 B` | 无 `*?*`、无 `Ls017` 递归 |
| `player_audio_task` 栈 | `16,384 B` | 静态 **`1,744 B`** | 实机峰值 `1,448 B` | 解码与 DMA 回调 |
| `player_reader_task` / `ui_task` / `msp` | `16K / 16K / 4K` | — | 实机峰值 `1,208 / 6,968 / 680 B` | `ETH_IRQHandler` 静态 `132 B` |

---

## 构建、测试与烧录

### 1. 拉取子模块
```powershell
git submodule update --init -- third_party\sy-rtos third_party\stm32cubef7 third_party\lvgl
git -C third_party\stm32cubef7 submodule update --init -- `
  Drivers\STM32F7xx_HAL_Driver Drivers\CMSIS\Device\ST\STM32F7xx `
  Drivers\BSP\STM32746G-Discovery Drivers\BSP\Components\Common `
  Drivers\BSP\Components\wm8994 Drivers\BSP\Components\n25q128a `
  Drivers\BSP\Components\rk043fn48h
```

### 2. 宿主机测试（MSVC C11 `/W4 /WX`，71 个可执行文件）
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release
```

### 3. IAR EWARM 9.1 编译（Warnings-as-Errors）
```powershell
# Standalone Debug（仅开发调试，会覆盖 SBSFU Bootloader）
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" `
  "iar\SY-RTOS-MP3Player.ewp" -make Debug

# 签名 Secure OTA 固件包（推荐，不改动 Bootloader）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem `
  -AppVersion 1.5.0 -SecurityCounter 3 -InitialFloor 1 `
  -OutputDir iar\Secure\Signed\v1_5_0
```

### 4. 100M LAN OTA 升级与常用命令
```powershell
# 一键局域网 OTA 升级（也可以在浏览器 System 页拖拽 .sfb 上传）
curl.exe --noproxy "*" --fail --data-binary "@iar\Secure\Signed\v1_5_0\SY-RTOS-MP3Player_v1.5.0-sec3.sfb" `
  http://mp3player.local/api/ota

# 局域网无损音频推流（支持 --tone / --file / Windows --loopback）
python tools\net\lan_dac_sender.py --host mp3player.local --loopback

# 局域网流式上传歌曲到 SD 卡（自动触发重扫）
curl.exe --noproxy "*" --data-binary "@song.mp3" `
  "http://mp3player.local/api/upload?path=/upload/song.mp3&rescan=1"
```

---

## 常用文档索引

- [SBSFU 安全启动、签名打包、LAN OTA 与全阶段实机验收记录](docs/guides/sbsfu-uart-update.md)
- [UI、DMA2D 与封面性能不变量](docs/guides/ui-display-invariants.md)
- [Phase 2 设置与故障排查指南](docs/guides/phase-two-player.md)
- [文档总索引（guides / debugging / superpowers）](docs/README.md) · [后续需求提案](docs/future-proposals.md)
- 设计文档与实现计划：
  - [Phase 1：100M 以太网 / Web Remote / LAN OTA](docs/superpowers/specs/2026-12-21-ethernet-lan-ota-design.md)
  - [Phase 2：远程控制台 / LSE RTC / Ambient / 音乐闹钟](docs/superpowers/specs/2026-12-22-lan-console-rtc-alarm-design.md)
  - [Phase 3：三源统一局域网音频接收器](docs/superpowers/specs/2026-12-23-lan-audio-receiver-design.md)
  - [Phase 4：浏览器直传 SD 卡传歌与曲库管理](docs/superpowers/specs/2026-12-26-browser-sd-uploader-design.md)

## 许可说明

请保留各第三方组件的原始声明。Helix MP3 核心遵循其随附的 RPSL/RCSL 协议；在分发或部署编译产物前请自行核对各子模块（SY-RTOS、STM32CubeF7、LVGL、FatFs、Helix MP3/AAC）的许可义务。
