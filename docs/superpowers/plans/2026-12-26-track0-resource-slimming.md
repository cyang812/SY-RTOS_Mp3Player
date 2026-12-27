# Track 0 — 资源瘦身（Flash / SRAM1 / Web UI）实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在不裁剪核心功能、不改动外部 QSPI Flash 内容与布局的前提下，将 Active Flash (`A0 + P1`) 剩余提升至 `>= 40 KiB`（目标 `>= 60 KiB`），Internal RAM (`P3`) 剩余提升至 `>= 11 KiB`，并将 `net_webui_html_gz` 压至 `<= 12,500 B`。

**Architecture:** 分层独立落地 5 类低风险瘦身：1) 将互斥的 `aiff_stream.c` / `wav_ext_stream.c` `staging_pcm` 迁入既有 `decoder_sdram` 联合体（零 `.sdram` 增量，立省 `9,216 B` SRAM1）；2) 在 `config/lv_conf.h` 关闭未使用的 LodePNG 编码器与辅助块解析；3) 将 IAR `Debug` / `Secure` 全局默认优化从 `-On` 切为 `-Ohz`（`CCAllowList=11111110`），`Net` 组切为 `-Ohz`，保留 `Decoders` 为 `-Ohs`；4) 增强 `tools/net/pack_webui.py` 纯 Python 安全压缩并重生成 `middleware/net/net_webui_asset.h`；5) 仅精简非协议契约的人类可读文案，最后通过主机全量测试、IAR 双配置零警告编译及实机音频/UI/网络回归。

**Tech Stack:** C11 (`--fpu=None`, 零 C 堆), IAR EWARM 9.1 (`iarbuild.exe`, `CCDiagWarnAreErr=1`), MSVC `/W4 /WX` (`tests/run-host.ps1`), Python 3 stdlib (`tools/net/pack_webui.py`, `tools/uart_test.py`), STM32F746G-Discovery.

**Spec:** [2026-12-26-track0-resource-slimming-design.md](../specs/2026-12-26-track0-resource-slimming-design.md)

## Global Constraints

- Active Flash (`A0 + P1`, `0x08040400..0x080FFFFF`, `785,408 B`): 剩余硬底线 `>= 40 KiB`，目标 `>= 60 KiB`（基线 `~7,771 B`）。
- Internal RAM (`P3`, `307,200 B`): 剩余 `>= 11 KiB`（基线 `~2,230 B`）。
- `.dma` (`0x2004C000..0x2004FFFF`, `16,384 B`): 剩余维持 `>= 2,752 B`（不恶化）。
- `.sdram` (`0xC04C0000..0xC07FFFFF`, `8,388,608 B`): 剩余维持 `>= 102,400 B`（`100 KiB` 门限，不恶化）。
- Web UI Gzip (`NET_WEBUI_HTML_GZ_LEN`): 上限 `14,336 B`，本轮目标 `<= 12,500 B`（基线 `13,136 B`）。
- 禁止修改外部 QSPI Flash 内容/分区/XIP 字体布局（Montserrat `12/14/16/20/24` 保留在内部 Flash）。
- 禁止修改 `third_party/lvgl`、`third_party/stm32cubef7`、`third_party/sy-rtos` 子模块。
- 禁止缩减 `os_idle_stack`（复用 `OS_TASK_STACK_WORDS`）或 `default_cover_pixels`。
- 禁止定义 `LODEPNG_NO_COMPILE_DISK` 或 `LODEPNG_NO_COMPILE_ERROR_TEXT`（`lv_lodepng.c` 直接调用 `lodepng_load_file()` 与 `lodepng_error_text()`）。
- IAR `-Ohz` / `-Ohs` 必须同时配置 `CCAllowList`（version `1`, state `11111110`）、`CCOptLevel=3`、`CCOptLevelSlave=3`、`CCOptStrategy=1`（`-Ohz`）或 `2`（`-Ohs`）。
- IAR `CCDiagWarnAreErr=1` 与 MSVC `/W4 /WX` 均须零警告。

## Review Focus

1. **`aiff_stream` / `wav_ext_stream` 共享 `decoder_sdram.pcm_staging.staging_pcm` 时的曲间残留**：切歌或重新 `open()` 时若 `staging_frames` 未清零，会读出上一曲残留采样；对应 Task 2 的主机测试验证。
2. **主机测试 `wav-ext-stream` / `aiff-stream` 缺链接 `decoder_sdram.c`**：`tests/run-host.ps1:91-92` 当前未包含 `middleware\decoders\decoder_sdram.c`，改动后会导致链接错误 `unresolved external symbol decoder_sdram`；对应 Task 2。
3. **IAR `CCAllowList` 在 `Helix` / `LVGL` 组开启后可能因内联导致代码膨胀**：必须对照 `.map` 字节数验证；对应 Task 4。
4. **`tools/net/pack_webui.py` 增强 JS 注释剔除误伤字符串中的 `/*`、`//`、`http://` 或正则表达式字面量**：必须用状态机扫描字符串/注释，并通过 `gzip` 往返校验和实机浏览器加载验证；对应 Task 5。
5. **精简 `uart_cmd.c` 文案破坏 `tools/uart_test.py` 或串口遥测正则断言**：不得改动任何命令名、`[mp3]`/`[fault]`/`[ui]`/`[stack]` 前缀或关键 `key=value` 字段；对应 Task 6 与 Task 7。

---

### Task 1: 创建特性分支并记录 `.map` 基线

**Files:**
- Modify: 无（仅分支与基线数据采集）

**Interfaces:**
- Produces: 当前 `v1.5.0-sec3` 基线 Flash / RAM / Web UI 数值，供 Task 2–7 对比增量。

- [ ] **Step 1: 从 `main` 切出特性分支**

Run: `git checkout -b feat/track0-resource-slimming`
Expected: Switched to a new branch `'feat/track0-resource-slimming'`（保持 `main` 干净，符合 `AGENTS.md`）。

- [ ] **Step 2: 记录 `iar/Secure/List/SY-RTOS-MP3Player.map` 当前基线**

Run a PowerShell command to print `Grand Total`, `A0 + P1` used/free, `P2 (.dma)` size, `P3` free, `net_webui_html_gz` size, and `lodepng.o` RO size from `iar/Secure/List/SY-RTOS-MP3Player.map`.
Expected: Baseline matches spec (`ro_code=571,912`, `ro_data=205,725`, `A0+P1 ~7,771 B` free, `lodepng.o=30,672 B`, `net_webui_html_gz=13,136 B`).

---

### Task 2: 将 `aiff_stream.c` 与 `wav_ext_stream.c` 的 `staging_pcm` 迁入 `decoder_sdram`

**Files:**
- Modify: `middleware/decoders/decoder_sdram.h`
- Modify: `middleware/decoders/aiff_stream.c:51`（及顶部 `#include`）
- Modify: `middleware/decoders/wav_ext_stream.c:69`（及顶部 `#include`）
- Modify: `tests/run-host.ps1:91-92`
- Test: `tests/decoder/aiff_stream_test.c`, `tests/decoder/wav_ext_stream_test.c`, `tests/audio/net_pcm_ring_test.c`

**Interfaces:**
- Produces: `decoder_sdram.pcm_staging.staging_pcm`（`int16_t[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS]`，`4,608 B`，联合体总大小保持 `98,816 B` 不变）。
- Consumes: 现有 `middleware/decoders/decoder_sdram.c` 定义的全局 `DecoderSdramScratch decoder_sdram`。

- [ ] **Step 1: 在 `tests/run-host.ps1` 中验证 `aiff-stream` 与 `wav-ext-stream` 基线并通过**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Decoder -Case wav-ext-stream` 与 `-Case aiff-stream`
Expected: PASS（记录改动前通过状态）。

- [ ] **Step 2: 更新 `middleware/decoders/decoder_sdram.h`**

在 `DecoderSdramScratch` 联合体中新增共享成员：

```c
    struct {
        int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    } pcm_staging;
```

（不改变任何既有成员或常量，`sizeof(DecoderSdramScratch)` 必须保持 `98816U`。）

- [ ] **Step 3: 修改 `middleware/decoders/aiff_stream.c` 与 `middleware/decoders/wav_ext_stream.c`**

- 在两文件顶部 `#include "decoder_sdram.h"`。
- 删除各自的 `static int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];`。
- 用 `#define staging_pcm (decoder_sdram.pcm_staging.staging_pcm)` 或直接替换全部引用为 `decoder_sdram.pcm_staging.staging_pcm`（确保 `sizeof staging_pcm` 语义仍为 `PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t)` = `4608U`）。
- 检查 `aiff_stream_open()` / `wav_ext_stream_open()`（及 `close()`）已将 `staging_frames` 与 `staging_pos` 复位为 `0`，确保无跨曲残留读取。

- [ ] **Step 4: 更新 `tests/run-host.ps1:91-92`**

为 `wav-ext-stream` 与 `aiff-stream` 两个用例的 `Sources` 数组追加 `'middleware\decoders\decoder_sdram.c'`。

- [ ] **Step 5: 在 `aiff_stream_test.c` / `wav_ext_stream_test.c` 补一条重新 `open()` 清空缓冲语义断言（可选若现有未覆盖）并运行相关主机测试**

Run:
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Decoder -Case wav-ext-stream
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Decoder -Case aiff-stream
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Audio -Case net-pcm-ring
```
Expected: 全部 PASS（`net-pcm-ring` 中的 `_Static_assert(sizeof(decoder_sdram) == 98816U)` 同步确认 `.sdram` 零增长）。

- [ ] **Step 6: Commit**

```bash
git add middleware/decoders/decoder_sdram.h middleware/decoders/aiff_stream.c middleware/decoders/wav_ext_stream.c tests/run-host.ps1
git commit -m "refactor(decoders): share staging_pcm in decoder_sdram to save 9.2 KiB SRAM1"
```

---

### Task 3: 在 `config/lv_conf.h` 裁剪未使用的 LodePNG 模块

**Files:**
- Modify: `config/lv_conf.h:80-81`

**Interfaces:**
- Consumes: `third_party/lvgl/src/libs/lodepng/lodepng.h`（保留 `LODEPNG_COMPILE_DISK`、`LODEPNG_COMPILE_ERROR_TEXT`）。

- [ ] **Step 1: 编辑 `config/lv_conf.h`**

在 `#define LODEPNG_NO_COMPILE_ALLOCATORS` 紧下方新增：

```c
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
```

- [ ] **Step 2: 编译 `Secure` 并记录 `lodepng.o` 字节变化**

Run: `& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Secure`
Expected: 0 errors, 0 warnings。解析 `iar/Secure/List/SY-RTOS-MP3Player.map` 中 `lodepng.o` 新的 `ro code + ro data` 与总 Flash 释放字节数（预期较基线 `30,672 B` 显著下降）。

- [ ] **Step 3: 运行 UI 相关主机测试确认 PNG 解码无回退**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui`
Expected: PASS。

- [ ] **Step 4: Commit**

```bash
git add config/lv_conf.h
git commit -m "perf(flash): disable unused LodePNG encoder and ancillary chunks"
```

---

### Task 4: 重构 IAR `Debug` / `Secure` 编译优化级别为默认 `-Ohz`

**Files:**
- Modify: `iar/SY-RTOS-MP3Player.ewp`

**Interfaces:**
- Produces: 全局 `-Ohz`（`CCAllowList` v1 `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=1`）；`Decoders` 显式保留 `-Ohs`（`CCOptStrategy=2`）；`Net` 改为 `-Ohz`（删除冗余 override 继承全局或显式 `-Ohz`）。

- [ ] **Step 1: 修改 `iar/SY-RTOS-MP3Player.ewp` 项目级 `Debug` 与 `Secure` ICCARM 配置**

在两个 configuration 的 `<settings><name>ICCARM</name><data>` 中，将：
- `CCOptLevel` 设为 `3`
- `CCOptLevelSlave` 设为 `3`
- `CCOptStrategy` 设为 `1`（`-Ohz`）
- 新增 `CCAllowList`（`<version>1</version><state>11111110</state>`）

- [ ] **Step 2: 调整 group 级覆盖**

- **`Decoders`**：保持 `Debug` 与 `Secure` 显式 `-Ohs`（`CCAllowList=11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`）。
- **`Net`**：在 `Debug` 与 `Secure` 中切换为 `-Ohz`（`CCOptStrategy=1`，保留 `CCAllowList=11111110`；或移除 override 直接继承项目级 `-Ohz`）。
- **`Helix` 与 `LVGL`**：先测试补齐 `CCAllowList=11111110` 后 `.map` 总 RO 体积是否进一步下降；若因内联反而变大，保留原配置并记录实测字节数。

- [ ] **Step 3: 分别全量编译 `Secure` 和 `Debug`，验证零警告并记录各组 `.map` 对比**

Run:
```powershell
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -build Secure
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -build Debug
```
Expected: 两者均 0 errors, 0 warnings；解析 `iar/Secure/List/SY-RTOS-MP3Player.map` 验证 Active Flash (`A0 + P1`) 剩余空间已突破 **`>= 40 KiB`**（预期 **`60–110+ KiB`**）。

- [ ] **Step 4: Commit**

```bash
git add iar/SY-RTOS-MP3Player.ewp
git commit -m "perf(iar): default Debug/Secure to -Ohz and keep Decoders at -Ohs"
```

---

### Task 5: 增强 `tools/net/pack_webui.py` 安全压缩并重生成 `net_webui_asset.h`

**Files:**
- Modify: `tools/net/pack_webui.py`
- Modify: `tools/net/webui.html`（仅在脚本增强后仍未达 `<= 12,500 B` 时做等价 CSS/JS 冗余清理）
- Modify: `middleware/net/net_webui_asset.h`（由脚本生成）
- Test: `tests/net/net_http_test.c`, `tests/net/net_service_test.c`

**Interfaces:**
- Produces: 更新后的 `NET_WEBUI_HTML_GZ_LEN` 与 `net_webui_html_gz[]`（目标 `<= 12,500 B`）。

- [ ] **Step 1: 为 `tools/net/pack_webui.py` 增加安全的 JS 注释/空白压缩函数 `minify_js_safe(js: str) -> str`**

要求纯 Python 标准库实现：
- 用单遍字符状态机跟踪 `'...'`、`\"...\"`、`` `...` `` 字符串与转义符 `\`，**只在字符串外部**剔除 `/* ... */` 块注释与 `// ...` 行尾注释（避免误伤 `http://` 与 URL 字符串）。
- 保留必要换行（防止 JS 自动分号插入 ASI 被破坏），剔除行首尾空白、空行及行尾 `;` 前多余空格。
- 保留脚本内既有 `gzip.decompress(gz) == minified` 往返校验。

- [ ] **Step 2: 运行打包脚本检查体积**

Run: `python tools\net\pack_webui.py`
Expected: 输出 `gzip=<N> B / 14336 B`。若 `<N>` 仍大于 `12,500 B`，在 `tools/net/webui.html` 中做等价无损精简（合并重复 CSS 规则、缩短长重复内部函数/局部变量名），不删减任何功能、控件或 API 调用，再重新运行 `python tools\net\pack_webui.py` 直至 `<= 12,500 B`。

- [ ] **Step 3: 运行网络主机测试验证资产加载**

Run:
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-service
```
Expected: 全部 PASS。

- [ ] **Step 4: Commit**

```bash
git add tools/net/pack_webui.py tools/net/webui.html middleware/net/net_webui_asset.h
git commit -m "perf(webui): safely minify inline JS and shrink gzipped asset"
```

---

### Task 6: 精简非协议契约的冗余文案与格式化字符串

**Files:**
- Modify: `app/uart_cmd.c`
- Modify: `app/player_ui.c`（仅存在明显重复格式化串/调试文案时修改）
- Modify: `app/net_service.c`（仅限内部日志/长错误文案，不动 JSON 字段/HTTP 路由）

**Interfaces:**
- Consumes: 现有 `tools/uart_test.py` 解析契约与 `AGENTS.md` 遥测字段（`[mp3]`, `[fault]`, `[ui]`, `[stack]`, `state=...`, `dec_err=...` 等）。

- [ ] **Step 1: 审计 `app/uart_cmd.c`、`app/player_ui.c`、`app/net_service.c` 中的高体积静态字符串**

用 `batch_search` 或脚本列出三者中长度 `>= 40` 字节的字符串字面量，区分：
- **禁止改动**：命令名、遥测前缀与 `key=value`、JSON 键名、HTTP 路由、状态码语义。
- **允许精简**：`help` 长说明、重复的错误提示前缀、长日志句子。

- [ ] **Step 2: 执行安全精简**

若纯文案精简可稳定省下明显空间（如 `>= 500 B`），执行最小改动；若收益微弱（如在 `-Ohz` 字符串合并后 `< 300 B`），跳过对应文件并在 commit/总结中说明。

- [ ] **Step 3: 重新编译 `Secure` 并运行对应主机测试**

Run:
```powershell
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Secure
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui
```
Expected: 0 errors, 0 warnings；主机测试全部 PASS。

- [ ] **Step 4: Commit（若有改动）**

```bash
git add app/uart_cmd.c app/player_ui.c app/net_service.c
git commit -m "chore(flash): trim redundant non-protocol string literals"
```

---

### Task 7: 全量门限验证、实机回归与结果汇总

**Files:**
- Modify: 仅在实机 `-Ohz` 下 `Net` 音频推流回退时，局部回退单文件（如 `net_radio.c` / `net_tcp.c` / `eth_net.c`）至 `-Ohs` in `iar/SY-RTOS-MP3Player.ewp`。

- [ ] **Step 1: 运行全量主机测试**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All`
Expected: All suites PASS (`/W4 /WX`, 0 errors, 0 warnings).

- [ ] **Step 2: 校验 `iar/Secure/List/SY-RTOS-MP3Player.map` 全部资源门限**

输出前后对比表并确认全部达标：
- Active Flash (`A0 + P1`) 剩余 `>= 40 KiB`（目标 `>= 60 KiB`）
- Internal RAM (`P3`) 剩余 `>= 11 KiB`
- `.dma` 剩余 `>= 2,752 B`
- `.sdram` 剩余 `>= 102,400 B`
- `NET_WEBUI_HTML_GZ_LEN <= 12,500 B`

- [ ] **Step 3: 烧录实机并执行回归验证**

- 烧录 Secure 镜像并重启，确认串口无 `assert` / `fault` / `fatal_uart_err`。
- 运行 `python tools\uart_test.py` 核心用例（播放、暂停、seek、状态遥测）。
- 逐格式验证 `MP3` / `FLAC` / `M4A` / `APE` / `WAV` / `AIFF` 与专辑封面（PNG/JPG）无 `dec_err` / `sd_err` / `underrun`。
- 检查 `[stack]` 水位余量与 `GET /api/stats`。
- 验证 Web UI `GET /` 正常加载交互、HTTP 上传与 `UDP 4010` LAN 音频推流无卡顿/丢包回退；若 `Net` 出现吞吐回退，仅将受影响热点文件局部切回 `-Ohs` 并重新验证。

- [ ] **Step 4: 若有调整则提交，汇报最终前后对比表**

汇报每项优化贡献的 exact bytes（Flash code / rodata / SRAM1 / Web UI Gzip）以及与目标门限的对比。
