# 项目文档索引（`docs/`）

本目录按用途与 [Superpowers](https://github.com/obra/superpowers) 工作流规范分类，方便快速定位设计规范、实施计划、运行指南、调试复盘与后续规划。

## 目录结构

| 目录 / 文件 | 用途 | 维护方式 |
| :--- | :--- | :--- |
| [future-proposals.md](future-proposals.md) | 后续需求提案、硬件挖潜方向与资源基线 | 持续维护的待办池 |
| `guides/` | 长期有效的运行指南、架构约束、烧录/OTA 手册与阶段验收记录 | 随代码演进同步更新 |
| `debugging/` | 故障复盘（Postmortems）与实机调试实战记录（SWD / SerialBot MCP） | 按事件归档，只增不改 |
| `superpowers/specs/` | `/brainstorming` 产出的正式设计规范（Design Specs） | Superpowers 标准目录 |
| `superpowers/plans/` | `/writing-plans` 产出的分步实施计划（Implementation Plans） | Superpowers 标准目录 |
| `images/` | `README.md` / `README_EN.md` 引用的实机 LVGL 截图、Web UI 截图与动图 | 随版本展示更新 |

---

## 快速导航

### 运行指南与架构约束（`guides/`）
- [sbsfu-uart-update.md](guides/sbsfu-uart-update.md) — SBSFU 安全启动、签名打包、100M LAN OTA 与各阶段实机验收记录
- [ui-display-invariants.md](guides/ui-display-invariants.md) — LVGL / DMA2D / LTDC / 封面解码性能不变量（改 UI 前必读）
- [phase-two-player.md](guides/phase-two-player.md) — Phase 2 播放器功能配置、字库与故障排查指南
- [phase-one-validation.md](guides/phase-one-validation.md) — Phase 1 可靠性与串口验收清单

### 调试与复盘（`debugging/`）
- [2026-12-13-flac-24bit-metadata-deadline.md](debugging/2026-12-13-flac-24bit-metadata-deadline.md) — 24-bit/48 kHz FLAC 播放中止三大叠加根因复盘
- [2026-12-13-mcp-hardware-debugging-walkthrough.md](debugging/2026-12-13-mcp-hardware-debugging-walkthrough.md) — `serialbot` MCP + `mcu-debug` MCP 联合实机调试实战记录

### Superpowers 规范与计划
- `superpowers/specs/` — 17 份历史与各阶段设计规范（含 Phase 1–4 网络、SBSFU、音频与 UI 设计）
- `superpowers/plans/` — 17 份对应分步实施计划

---

## 仓库根目录文档

仓库根目录仅保留入口级文件：
- [../README.md](../README.md) — 中文主说明文档
- [../README_EN.md](../README_EN.md) — 英文说明文档
- [../AGENTS.md](../AGENTS.md) — AI 编程助手构建、调试、测试与协作规范
- [../spec.md](../spec.md) — 核心架构、内存布局、MPU 与 RTOS 不变量总纲
