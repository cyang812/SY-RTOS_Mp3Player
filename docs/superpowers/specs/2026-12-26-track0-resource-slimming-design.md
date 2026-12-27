# Track 0 — 资源瘦身（Flash / SRAM1 / Web UI）正式设计 Spec

> **状态**：待审批（Approved 后进入实施计划 `docs/superpowers/plans/2026-12-26-track0-resource-slimming.md`）  
> **基线版本**：`v1.5.0-sec3`（`main` @ `9b87096`）  
> **目标硬件**：STM32F746G-Discovery（STM32F746NG @ 216 MHz，`--fpu=None`，零 C 堆）  
> **选定方案**：方案 B（均衡最大化：编译优化修复 + LodePNG 裁剪 + SRAM1 `staging_pcm` 复用 + `Net` 非热点 `-Ohz` + 文案/格式化精简 + Web UI 压缩优化）

---

## 1. 背景与目标（Intent & Why）

在 `v1.5.0-sec3` 基线下，Active Flash (`A0 + P1`) 与 Internal RAM (`P3`) 均已逼近上限，继续推进 `docs/future-proposals.md` 中的 Track A（双数字麦克风 / Line-In / S/PDIFRX / 背光调光）、Track B（Gapless / `.m3u` 歌单真编辑 / ReplayGain & Crossfade）和 Track C（小瑕疵修复）将立即触发链接溢出。

本轮 Track 0 瘦身的目的是：**在不裁剪现有核心功能、不改动外部 QSPI Flash 内容与布局的前提下，为后续所有 Track A–C 特性最大化腾出内部 Flash、SRAM1 与 Web UI Gzip 余量。**

### 1.1 当前资源基线（实测自 `iar/Secure/List/SY-RTOS-MP3Player.map`）

| 资源 | 总容量 | 当前已用 | 当前剩余 | 备注 |
| :--- | ---: | ---: | ---: | :--- |
| Active Flash (`A0 + P1`, `0x08040400..0x080FFFFF`) | `785,408 B` | `777,637 B` (`571,912` code + `205,725` rodata) | **`~7,771 B`** | 含段对齐损耗 |
| Internal RAM (`P3`: DTCM + SRAM1) | `307,200 B` | `~304,970 B` | **`~2,230 B`** | 来自基线文档 / `/api/stats` |
| `.dma` 非缓存区 (`0x2004C000..0x2004FFFF`) | `16,384 B` | `13,632 B` (`samples` 9216 + `bounce` 4096 + `rx/tx_desc` 320) | **`2,752 B`** | SD / Audio / ETH DMA 共享 |
| `.sdram` (`0xC04C0000..0xC07FFFFF`) | `8,388,608 B` | `~8,280,860 B` | **`~107,748 B`** | 门限 `>= 102,400 B`（仅余 ~5.3 KiB） |
| Web UI Gzip (`net_webui_html_gz`) | `14,336 B` | `13,136 B` | **`1,200 B`** | 由 `tools/net/pack_webui.py` 生成 |

### 1.2 关键瓶颈归因

1. **IAR `Secure` 默认优化级别为 `-On`（`CCOptLevel=0`）**：  
   在 `iar/SY-RTOS-MP3Player.ewp` 中，仅有 4 个 group 配置了覆盖：
   - `Helix`：`-Ohz`（`CCOptLevel=3; CCOptStrategy=1`）
   - `LVGL`：`-Ohz`（`CCOptLevel=3; CCOptStrategy=1`）
   - `Decoders`：`-Ohs`（`CCOptLevel=3; CCOptStrategy=2; CCAllowList=11111110`）
   - `Net`：`-Ohs`（`CCOptLevel=3; CCOptStrategy=2; CCAllowList=11111110`）
   其余 group 全部在 `-On` 下编译，包含：
   - `Player UI and metadata`：`115,990 B` code（其中 `player_ui.o` 单文件 `68,980 B`）
   - `Application`：`91,796 B` code（`net_service.o` `26,264 B`、`track_reader.o` `21,048 B`、`player.o` `20,156 B`、`uart_cmd.o` `10,584 B`）
   - `HAL`：`39,678 B` code（`stm32f7xx_hal_i2c.o` `6,990 B`）
   - `Board`：`22,558 B` code
   - `FatFs`：`9,898 B` code
   - `Display HAL`：`5,502 B` code、`Codec`：`3,520 B` code、`Display BSP`：`1,428 B` code
2. **`lodepng.o` 体积 `30,672 B`（`16,680 B` code + `13,992 B` rodata）**：  
   `config/lv_conf.h` 仅定义了 `LODEPNG_NO_COMPILE_ALLOCATORS`，未关闭编码器与辅助块解析。
3. **SRAM1 互斥解码暂存重复占用**：  
   `middleware/decoders/aiff_stream.c:51` 与 `middleware/decoders/wav_ext_stream.c:69` 各自静态分配了 `static int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS]`（各 `4,608 B`，合计 **`9,216 B`** SRAM1），而 AIFF 与 WAV-ext 播放完全互斥。
4. **文档/调试文案与格式化冗余**：  
   `uart_cmd.o` rodata `3,080 B`、`player_ui.o` rodata `3,483 B`、`net_service.o` 除 `13,136 B` `net_webui_html_gz` 外仍有 `~3,696 B` rodata。
5. **Web UI 压缩仍有余量**：  
   `tools/net/pack_webui.py` 目前只剔除了 HTML 注释、空白与 `<script>` 整行 `//` 注释，未剔除块注释或做安全 JS 压缩。

---

## 2. 目标、非目标与反目标

### 2.1 目标（Goals）
- **G1（Flash 腾挪）**：Active Flash (`A0 + P1`) 剩余空间从 `~7.8 KiB` 提升至 **`>= 60 KiB`**（硬底线 `>= 40 KiB`，争取 `60–100+ KiB`）。
- **G2（SRAM1 腾挪）**：Internal RAM (`P3`) 剩余空间从 `~2.2 KiB` 提升至 **`>= 11 KiB`**（主要通过将两个 `staging_pcm` 迁入 `decoder_sdram` 联合体，零 `.sdram` 增长）。
- **G3（Web UI 腾挪）**：`net_webui_html_gz` 在不删减任何现有 UI 功能/API 交互的前提下，尽可能下压（目标至少多腾出 **`>= 600 B`**，即 `<= 12,500 B`，极限以内联 JS/CSS 安全压缩结果为准）。
- **G4（零功能回退）**：主机测试全套（`-Suite All`）通过，实机音频解码（MP3/FLAC/M4A/APE/WAV/AIFF）、LVGL 交互/帧率、Ethernet/HTTP/WebUI/UDP `4010`/TCP `2323` 与 UART CLI 全部保持一致。

### 2.2 非目标（Non-Goals）
- **NG1**：不修改外部 QSPI Flash 的任何内容、分区或 XIP 字体布局（Montserrat `12/14/16/20/24` 共 `97,848 B` 继续留在内部 Flash）。
- **NG2**：不修改 `third_party/lvgl`、`third_party/stm32cubef7`、`third_party/sy-rtos` 子模块。
- **NG3**：不缩减 `os_idle_stack`（`16,384 B` SRAM1）——它在 `third_party/sy-rtos/kernel/os.c:65` 中复用全局宏 `OS_TASK_STACK_WORDS`，改动会影响所有任务栈安全水位。
- **NG4**：不做 `default_cover_pixels`（`27,648 B` SRAM1）缩尺寸重构，避免影响现有 UI 视觉基线。
- **NG5**：不在本轮顺手做 Track A/B/C 的功能改动（保持 PR/分支职责单一）。

### 2.3 反目标（Anti-Goals）
- 若优化导致任意音频格式解码出现 underrun / `dec_err`、或 LVGL 刷屏/封面解码明显卡顿，视为失败。
- 若为省字节而删减或破坏 `uart_cmd.c` 中 `tools/uart_test.py` 依赖的命令名或遥测字段（`[mp3]`/`[fault]`/`[ui]`/`[stack]`），视为失败。
- 若引入新的 IAR 警告（`CCDiagWarnAreErr=1`）或 MSVC `/W4 /WX` 警告，视为失败。
- 若 `.sdram` 剩余低于 `102,400 B`（`100 KiB`）门限，视为失败。

---

## 3. 硬约束（Constraints）

1. **IAR 构建规则**：Warnings-as-errors (`CCDiagWarnAreErr=1`)；`--fpu=None`。
2. **IAR `-Ohz` / `-Ohs` 配置格式**（见 `AGENTS.md`）：
   - `-Ohs`（速度优先）：`CCAllowList` version `1` state `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`。
   - `-Ohz`（体积优先）：`CCAllowList` version `1` state `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=1`。
   - **禁止**遗漏 `CCAllowList`（否则 IAR 会隐式传 `--no_cse --no_unroll --no_inline --no_code_motion --no_tbaa --no_clustering --no_scheduling`）。
   - 注意同步检查 `Debug` 与 `Secure` 两个 configuration（至少确保 `Secure` 达标，推荐 `Debug` 与 `Secure` 保持一致的优化策略，避免两套配置行为分裂）。
3. **LodePNG 开关限制**：经源码检索确认 `third_party/lvgl/src/libs/lodepng/lv_lodepng.c` 直接调用了 `lodepng_load_file()`（依赖 `LODEPNG_COMPILE_DISK`）和 `lodepng_error_text()`（依赖 `LODEPNG_COMPILE_ERROR_TEXT`）。因此 **`config/lv_conf.h` 不能定义 `LODEPNG_NO_COMPILE_DISK` 与 `LODEPNG_NO_COMPILE_ERROR_TEXT`**；仅允许新增 `LODEPNG_NO_COMPILE_ENCODER` 与 `LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS`。
4. **主机测试兼容性**：`middleware/decoders/decoder_sdram.h` 中 `decoder_sdram` 联合体被多个解码器共享，且 host tests 也会链接 `aiff_stream.c` / `wav_ext_stream.c`（需确认 `decoder_sdram` 在对应测试目标中已定义）。
5. **外部子模块只读**：所有改动严格限定在仓库自有目录（`app/`、`bsp/`、`config/`、`iar/`、`middleware/`、`tools/`、`tests/`、`docs/`）。

---

## 4. 方案对比（Approaches）

| 方案 | 核心手段 | 预估收益 | 风险与代价 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **A. 保守低风险** | 非热点组切 `-Ohz` + LodePNG 关 encoder/ancillary + `staging_pcm` 并入 `decoder_sdram` | Flash `+40–80 KiB`，SRAM1 `+9.2 KiB` | 最低；但保留了 `Net` 全组 `-Ohs`、文案冗余与 Web UI 未压缩余量 | 未选 |
| **B. 均衡最大化** | 方案 A + `Net` 默认 `-Ohz`（保留必要热点文件 `-Ohs`）+ `uart_cmd`/`player_ui`/`net_service` 冗余文案精简 + `tools/net/pack_webui.py` 增强安全压缩 | Flash `+60–110+ KiB`，SRAM1 `+9.2 KiB`，Web UI `+0.6–2 KiB` | 中低；需完成全量主机测试 + 实机音频/UI/LAN 音频推流回归 | **已选** |
| **C. 激进瘦身** | 方案 B + Montserrat 字集裁剪 / 缩减字号 + 重构 `default_cover_pixels` | 额外 Flash `+30–60 KiB`，SRAM1 `+20 KiB` | 高；引入字体构建维护成本与 UI 视觉基线变化 | 未选 |

---

## 5. 详细设计（Detailed Design）

### 5.1 模块 1：IAR 编译优化策略重构（`iar/SY-RTOS-MP3Player.ewp`）

将所有非热点代码从 `-On` / `-Ohs` 切换到 `-Ohz`（`CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=1`, `CCAllowList=11111110`），仅对实测确实影响实时性或吞吐的热点保留 `-Ohs`（`CCOptStrategy=2`）。

| Group / File | 原配置（Secure） | 新配置（Secure） | 原因 |
| :--- | :--- | :--- | :--- |
| `Player UI and metadata` | `-On` | **`-Ohz`** | `player_ui.o`（69.0 KiB）等 UI 控制逻辑体积大；像素混合在 DMA2D/LVGL |
| `Application` | `-On` | **`-Ohz`** | `net_service.o`、`track_reader.o`、`uart_cmd.o`、`status_report.o`、`usb_msc_bot.o` 等均非 CPU 瓶颈 |
| `HAL` | `-On` | **`-Ohz`** | `39.7 KiB` 外设驱动初始化/控制代码 |
| `Board` | `-On` | **`-Ohz`** | `22.6 KiB` 板级初始化与外设粘合（`audio_out.c` 为 DMA 搬运，非重计算） |
| `FatFs` | `-On` | **`-Ohz`** | `9.9 KiB` 文件系统逻辑 |
| `Codec` | `-On` | **`-Ohz`** | `3.5 KiB` WM8994 寄存器配置 |
| `Display BSP` / `Display HAL` | `-On` | **`-Ohz`** | `6.9 KiB` LTDC/DMA2D 初始化与封装 |
| `Decoders` | `-Ohs` | **`-Ohs`（保留）** | FLAC / ALAC / AAC / APE 定点解码核心，实时性敏感 |
| `Helix` | `-Ohz` | **`-Ohz`（保留）** | 当前已为 `-Ohz`（若实测 MP3 性能充足保持不变） |
| `LVGL` | `-Ohz` | **`-Ohz`（保留）** | 当前已为 `-Ohz` |
| `Net` | `-Ohs` | **`-Ohz`（全组默认）** | 协议栈 `58.2 KiB`；实施阶段实测 LAN 音频推流 `UDP 4010` 与 HTTP 上传吞吐，**仅在出现回退时**对单文件（如 `net_radio.c` / `net_tcp.c` / `eth_net.c`）局部回调 `-Ohs` |

> **builder 决策点**：`CCAllowList` 同时补齐至 `Helix` 与 `LVGL` 组（当前 XML 未显式写出 `CCAllowList`），但需在实编对比 `.map` 后确认总字节数确实下降而非上升；若某组加上 `CCAllowList` 后反而变大（如内联膨胀），按实测更小者保留并记录原因。同时，需检查并同步确认 `player.c` / `display.c` / `ui_artwork.c` 在 `-Ohz` 下无明显帧率/延迟回退。

### 5.2 模块 2：LodePNG 编译期裁剪（`config/lv_conf.h`）

在 `config/lv_conf.h` 现有 `LODEPNG_NO_COMPILE_ALLOCATORS` 旁新增：

```c
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
```

**已验证约束**：
- **不定义** `LODEPNG_NO_COMPILE_DISK`（`lv_lodepng.c:149` 调用 `lodepng_load_file`）。
- **不定义** `LODEPNG_NO_COMPILE_ERROR_TEXT`（`lv_lodepng.c:154` 调用 `lodepng_error_text`）。
- `app/ui_artwork.c` 仅使用 `lodepng_zlib_decompress`、`lodepng_state_init`、`lodepng_decode`、`lodepng_state_cleanup`，不依赖编码器或辅助块（如 ICC/tEXt/gAMA/cHRM/pHYs/tIME）。

**预期收益**：剔除 PNG 编码器、zlib deflate 压缩器及辅助块解析逻辑与常量表（预期数 KiB 至 ~10 KiB Flash）。

### 5.3 模块 3：SRAM1 `staging_pcm` 迁入 `.sdram` 联合体

涉及文件：
- `middleware/decoders/decoder_sdram.h`
- `middleware/decoders/aiff_stream.c`
- `middleware/decoders/wav_ext_stream.c`

设计：
在 `DecoderSdramScratch` 联合体（当前最大成员约 `98,816 B`）中新增两个互斥分支（或一个共享 `pcm_staging` 分支）：

```c
    struct {
        int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    } pcm_staging;
```

将 `aiff_stream.c` 与 `wav_ext_stream.c` 各自的文件级 `static int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];` 移除，改为引用 `decoder_sdram.pcm_staging.staging_pcm`。

**收益与安全证明**：
- **立省 `9,216 B` Internal SRAM1**（`4,608 B × 2`）。
- **`.sdram` 增量为 `0 B`**（`4,608 B` 远小于联合体既有 `98,816 B` 尺寸）。
- **并发安全性**：同一时刻播放器仅激活一种解码器，`aiff_stream` 与 `wav_ext_stream` 不会与 FLAC/M4A/APE/`net_pcm` 并行使用；注意在 `aiff_stream_open()` / `wav_ext_stream_open()` / `close()` 中确认 `staging_frames` 状态复位，避免读到旧曲残留数据。
- **主机测试注意点**：检查 `tests/` 中编译 `aiff_stream.c` / `wav_ext_stream.c` 的测试目标是否已链接提供 `decoder_sdram` 定义的文件；若缺失，补充到测试源码列表或测试 stub。

### 5.4 模块 4：冗余文案与格式化字符串精简

范围严格限制在**非协议字段、非解析契约**的纯人类可读文案：
- `app/uart_cmd.c`（rodata `3,080 B`）：审计 `help` 文本、重复提示前缀、长错误描述，在不改变任何命令名、参数格式与 `tools/uart_test.py` 正则断言的前提下做精简合并。
- `app/player_ui.c`（rodata `3,483 B`）：审计重复的格式化字符串常量、冗余调试/状态文案。
- `app/net_service.c`：审计仅用于日志或错误响应体中的长静态文案，**禁止**改动任何 JSON 字段名、HTTP 路由、状态码语义与 WebSocket 事件类型。

### 5.5 模块 5：Web UI 安全压缩增强（`tools/net/pack_webui.py` + `tools/net/webui.html`）

1. 增强 `tools/net/pack_webui.py`：
   - 在 `<script>` 压缩中安全剔除无副作用的 `/* ... */` 块注释（避开字符串字面量与 URL `http://` / 正则）、合并连续空白、剔除行尾分号前冗余空格。
   - **要求**：不引入外部 Node.js / npm 依赖，纯 Python 标准库实现；保留 `gzip.decompress(gz) == minified` 往返校验。
2. 若上述脚本增强后仍有明显优化空间，再对 `tools/net/webui.html` 做轻量、等价的 CSS/JS 冗余清理（如合并重复样式声明、缩短仅内部使用的局部辅助变量），**不删减任何页面功能、控件或文案可读性**。
3. 重新生成 `middleware/net/net_webui_asset.h`，并更新 `net_service_test.c` / `net_http_test.c`（现有测试直接引用 `net_webui_html_gz` 与 `NET_WEBUI_HTML_GZ_LEN`，自动兼容）。

---

## 6. 验收与验证标准（Verification Gates）

实施完成后，必须依次通过以下全部验证门限，并在最终总结中记录前后 `.map` 对比表：

1. **编译零警告（IAR `Debug` 与 `Secure`）**：
   - `iarbuild.exe "iar\SY-RTOS-MP3Player.ewp" -make Secure`（0 errors, 0 warnings）
   - `iarbuild.exe "iar\SY-RTOS-MP3Player.ewp" -make Debug`（0 errors, 0 warnings）
2. **资源门限（取自 `iar/Secure/List/SY-RTOS-MP3Player.map`）**：
   - Active Flash (`A0 + P1`) 剩余：`>= 40 KiB`（目标 `>= 60 KiB`）
   - Internal RAM (`P3`) 剩余：`>= 11 KiB`（较基线 `2,230 B` 提升 `>= 9 KiB`）
   - `.dma` 剩余：维持 `>= 2,752 B`（不恶化）
   - `.sdram` 剩余：维持 `>= 102,400 B`（不恶化）
   - Web UI `NET_WEBUI_HTML_GZ_LEN`：`<= 12,500 B`（目标较 `13,136 B` 至少再省 `>= 636 B`）
3. **主机全量测试**：
   - `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All` 全部通过（MSVC `/W4 /WX`）
4. **实机回归检查**：
   - 烧录 Secure 镜像并启动，确认无 fault/assert；
   - 验证 `MP3` / `FLAC` / `M4A` / `APE` / `WAV` / `AIFF` 播放与 seek 无 `dec_err` / `sd_err` / `underrun`；
   - 验证 PNG / JPG 专辑封面解码正常（`LODEPNG_NO_COMPILE_ENCODER` 与 `LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS` 无影响）；
   - 验证 `tools/uart_test.py` 核心用例及 `[stack]` 水位无异常；
   - 验证 Web UI `GET /` 加载、状态刷新与 LAN 音频推流（`UDP 4010`）无卡顿/回退（若 `-Ohz` 导致 `Net` 吞吐下降，仅对受影响单文件回退 `-Ohs` 并记录）。

---

## 7. 留给实施者的工程判断（Left to Builder）

- 实施时先逐项落地并分别记录每一步的 Flash / SRAM1 字节变化（便于定位哪个改动贡献最大、以及是否出现某个组 `-Ohz` 反而变大或触发性能回退）。
- 若 `uart_cmd.c` / `player_ui.c` / `net_service.c` 的纯文案精简收益很小（例如 `< 1 KiB`）且影响可读性，允许适度收敛，优先保住高性价比的优化。
- `tools/net/pack_webui.py` 的 JS 安全压缩若遇到字符串/正则边界风险，优先保持保守安全规则（如仅做行级与 CSS/HTML 安全精简 + 源码侧低风险合并）。
