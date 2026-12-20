<p align="center">
  <img src="assets/icons/app_icon_256.png" width="96" height="96" alt="ScreenTranslate icon" />
</p>

<h1 align="center">ScreenTranslate</h1>

<p align="center">
  原生 Windows x64 的本地大模型截屏翻译、划词取词与离线 OCR 桌面工具
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Version-v0.1.0-0A84FF?style=flat-square" alt="v0.1.0" />
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-0A84FF?style=flat-square" alt="Windows x64" />
  <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%7C%20DComp%20%7C%20WebView2-1C1C1E?style=flat-square" alt="C++20 DComp WebView2" />
  <img src="https://img.shields.io/badge/Model-Hy--MT3--1.8B--Q8__0-34C759?style=flat-square" alt="Hy-MT3-1.8B" />
  <img src="https://img.shields.io/badge/OCR-PP--OCRv6%20small%20Offline-5856D6?style=flat-square" alt="Offline OCR" />
  <img src="https://img.shields.io/badge/API-OpenAI%20Compatible-FF9500?style=flat-square" alt="OpenAI Compatible API" />
</p>

---

## 为什么做这个项目

日常查外文文档、看截图、刷网页时，市面上的翻译工具要么必须联网把内容传到云端，要么后台常驻大模型吃满显存，要么需要配置一堆复杂环境。既然核心需求其实很纯粹——**本机离线完成主窗翻译、截屏 OCR、划词取词，并给浏览器扩展提供一个顺手的本机 API**——于是基于 **C++20 + Direct2D/DirectComposition 原生卡片 + WebView2 / React 19** 做了这款 **ScreenTranslate**。

它不需要管理员权限，也不依赖任何云端账号；启动时不占显存，收到请求才按需拉起推理与 OCR 进程，空闲后自动彻底释放，尽量贴合 Windows 11 的日常桌面使用直觉。

---

## 能做到的事（v0.1.0）

- **主窗口多语互译（流式 + 无损长文分块）**
  - 支持源语言 **自动检测** 及 **简体中文 / 繁体中文 / 英语 / 日语 / 韩语 / 法语 / 德语 / 西班牙语 / 俄语** 互译；源语言为“自动检测”时自动禁用交换按钮。
  - 实时流式输出译文，单次最多支持 **256 KiB UTF-8** 文本；长文本自动智能分块并无损拼合，若某个分块被截断可单独重译。
  - 支持 `Ctrl+Enter` 快捷提交、草稿自动保留，以及悬浮卡“转入主窗”后的一键撤销还原。
- **截屏 OCR 翻译（WGC + 离线 PP-OCRv6 small）**
  - 默认全局快捷键 `Ctrl+Alt+T`（可在设置中自由修改为 `Ctrl/Alt/Shift/Win` + `A–Z / 0–9 / F1–F12`）。
  - 基于 Windows Graphics Capture 框选屏幕任意区域，交由独立子进程 `OcrWorker.exe`（ONNX Runtime + `PP-OCRv6 small`）离线识别；识别期间可自动预加载翻译模型，缩短首次出字等待。
  - 译文通过轻量 **DirectComposition 原生悬浮卡片** 展示，支持固定、复制、逐句对照、完整键盘导航与 UIA 无障碍访问，也可一键转入主窗改字重译。
- **划词取词与悬停取词（默认关闭）**
  - 可在系统托盘或主窗口底栏独立开关 **拖选翻译** 与 **悬停取词**。
  - 内置桌面内存 LRU 缓存，重复查询直接秒开且不唤醒大模型；支持添加排除应用列表（如密码管理器）。
- **本机 OpenAI 兼容 API（默认开启，零云端）**
  - 默认仅监听本机回环地址 **`127.0.0.1:17863`**，Bearer API Key 由当前用户 **Windows DPAPI** 加密保护。
  - 提供 `GET /health`、`GET /v1/models`、`POST /v1/chat/completions`（流式 / 非流式），可直接接入 **沉浸式翻译** 等浏览器扩展：
    - Base URL：`http://127.0.0.1:17863/v1`
    - 沉浸式翻译地址：`http://127.0.0.1:17863/v1/chat/completions`
    - 模型 ID：`Hy-MT3-1.8B-Q8_0`
    - 支持 Allowed Origins 白名单、自定义端口、速率限制与一键轮换密钥。
- **按需加载、低闲置占用**
  - 软件启动时**不加载**翻译模型，也不常驻图形渲染设备；收到有效请求后立即按需加载。
  - 全部翻译任务结束 **`120` 秒**（可调）后自动退出 `llama-server.exe` 归还显存；`OcrWorker.exe` 空闲 **`15` 秒**（可调）后自动退出；收起主窗口到托盘后自动释放 WebView2 进程组。
- **轻量安装与按需扩展**
  - 安装包仅 **`42.20 MiB`**，内置主程序、`llama.cpp` CPU 多指令集后端与 `PP-OCRv6 small` 离线 OCR。
  - 附带 **`下载翻译模型.cmd`**：自动探测 ModelScope / HF-Mirror / Hugging Face 连通性与下载速度，选最快源断点续传并校验 SHA-256。
  - 附带 **`启用GPU加速(CUDA).cmd`**：自动检测 NVIDIA 显卡，从官方 `llama.cpp` `b13361` Release 按需下载并校验 CUDA 13.5 加速库。
- **现代化 Fluent UI 与内置诊断**
  - 主窗口支持跟随系统浅色 / 深色 / 高对比度主题、品牌靛蓝与系统强调色、Mica / 纯色底面及“减少动画”开关。
  - `诊断与关于` 页展示构建提交号、Web 构建 ID、离线 OCR 真实健康状态，支持一键 **自检 OCR**、按等级筛选脱敏日志及预览 / 复制脱敏诊断报告。

---

## 系统要求

- **操作系统**：Windows 10（1903+）/ Windows 11 x64（推荐 Windows 11，以获得最佳 Mica 材质、WGC 截屏与字体体验）
- **运行时**：Microsoft Edge WebView2 Evergreen Runtime（Windows 11 默认预装）
- **硬件建议**：
  - **内存**：建议 8 GB 及以上
  - **磁盘**：约 2.5 GB 可用空间（CPU 基础版约 100 MB + 1.8B 模型约 1.8 GB；如启用 CUDA 加速另需约 0.75 GB）
  - **显卡（可选）**：支持 NVIDIA CUDA 的独显可一键启用 GPU 加速（加载约 3～5 秒）；无独显自动使用 CPU 多指令集推理

---

## 安装方法

### 方式一：轻量 Windows 安装包（推荐）

1. 前往 GitHub [Releases](../../releases) 页面下载 **`ScreenTranslate-Setup-0.1.0-x64.exe`**（仅 **`42.20 MiB`**）。
2. 双击运行安装向导完成安装（默认安装到 `%LOCALAPPDATA%\Programs\ScreenTranslate`，无需管理员权限）。
3. **下载 1.8B 翻译模型（必选）**：在安装完成页勾选「自动测速并下载 1.8B 翻译模型」，或稍后从开始菜单 / 双击安装目录下的 **`下载翻译模型.cmd`**。
4. **启用 NVIDIA GPU 加速（可选）**：拥有 NVIDIA 显卡的用户可在安装完成页勾选，或双击 **`启用GPU加速(CUDA).cmd`**。

### 方式二：一键脚本下载模型与 GPU 加速包

#### 1. 自动测速下载 1.8B 翻译模型

默认使用腾讯混元开源翻译模型 **`Hy-MT3-1.8B-Q8_0.gguf`**（`1,908,528,448` 字节，约 **1.78 GiB**）：

- **SHA-256**：`03e246991a57d31fe01ac203331e032eabd327ffd0098e570411b811f6119af8`
- **内置探测源**（自动测速排序、断点续传、失败自动切换）：
  - **ModelScope（魔搭社区，国内推荐）**：`Tencent-Hunyuan/Hy-MT3-1.8B-GGUF`
  - **HF-Mirror（镜像源）**：`tencent/Hy-MT3-1.8B-GGUF`
  - **Hugging Face（官方源）**：`tencent/Hy-MT3-1.8B-GGUF`

双击根目录 **`下载翻译模型.cmd`**，或在 PowerShell 中运行：

```powershell
# 自动检测网络连通性与速度，挑选最快源下载并校验 SHA-256
.\scripts\download_model.ps1

# 仅探测各镜像源连通性与速度，不实际下载
.\scripts\download_model.ps1 -ProbeOnly

# 手动指定源（modelscope / hf-mirror / huggingface）
.\scripts\download_model.ps1 -Source modelscope

# 下载到自定义目录（之后在“设置 → 模型与性能”中选择该目录即可）
.\scripts\download_model.ps1 -ModelDir "D:\AI\models"
```

#### 2. 可选：启用 NVIDIA CUDA 13.5 GPU 加速

双击根目录 **`启用GPU加速(CUDA).cmd`**，或在 PowerShell 中运行：

```powershell
# 仅检测显卡与 CUDA 运行库状态
.\scripts\download_cuda.ps1 -CheckOnly

# 自动从官方 llama.cpp b13361 下载并校验 SHA-256，仅提取 4 个 GPU DLL
.\scripts\download_cuda.ps1
```

> **提示**：如处于代理网络环境，运行脚本前可先设置环境变量：`$env:HTTPS_PROXY = "http://127.0.0.1:7890"`。

### 方式三：从源码编译

下载 **`ScreenTranslate-0.1.0-source.zip`** 或克隆仓库。

**前置工具**：
- Visual Studio 2022 / 2026（含 MSVC x64 C++ 工具链与 Windows SDK）
- CMake ≥ 3.28 与 Ninja
- vcpkg（依赖已在 `vcpkg.json` 中声明：`boost-asio`、`boost-beast`、`boost-json`、`gtest`、`wil`、`unofficial-webview2`）
- Node.js 20+ 与 npm

**编译与测试命令**（在 VS Developer PowerShell 中执行）：

```powershell
# 1. 构建前端静态资源
npm --prefix .\ui\web install
npm --prefix .\ui\web run build

# 2. 配置并编译 C++ Release x64
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release

# 3. 运行单元测试与前端检查
.\out\build\windows-x64-release\st_unit_tests.exe --gtest_brief=1
npm --prefix .\ui\web test
npm --prefix .\ui\web run typecheck
```

<details>
<summary>运行时依赖目录说明（从源码自行打包时参考）</summary>

源码仓库不包含大体积二进制运行时与模型文件：
- `runtime/llama/`：从官方 `ggml-org/llama.cpp` Releases（当前对应 **`b13361`**）获取 `llama-server.exe` 及 CPU/CUDA 动态库。
- `runtime/ocr/`：`OcrWorker.exe` 编译产物、`onnxruntime.dll` 与 RapidOCR `PP-OCRv6_det_small.onnx` / `PP-OCRv6_rec_small.onnx`。
- `models/`：运行 **`下载翻译模型.cmd`** 自动获取 `Hy-MT3-1.8B-Q8_0.gguf`。
- `packaging/`：提供 `stage_portable.ps1`、`build_installer.ps1`（Inno Setup 6）与 `build_source_zip.ps1`。

</details>

---

## 使用方法

### 快速上手

1. 启动 **ScreenTranslate**，主窗口默认为 `自动检测 → 简体中文`。
2. **输入翻译**：在左侧输入或粘贴文字，按 `Ctrl+Enter` 或点击 **翻译**；首次请求会自动拉起推理后端加载模型，完成后流式输出译文。
3. **截屏翻译**：按 `Ctrl+Alt+T`（或点击主窗右上角 **截图** / 系统托盘菜单），框选屏幕任意区域即可离线识别并弹出悬浮译文卡片。
4. **划词取词**：点击主窗口底栏或右键系统托盘，按需开启 **拖选翻译** / **悬停取词**。
5. **接入沉浸式翻译**：在扩展设置中选择 OpenAI 兼容服务，填入 `http://127.0.0.1:17863/v1/chat/completions`、模型 `Hy-MT3-1.8B-Q8_0`，并在 `设置 → 本机 API` 中复制密钥。
6. **状态与排障**：打开 `设置 → 诊断与关于`，可点击 **自检 OCR** 验证离线识别链路，或筛选并复制脱敏诊断报告。

### 默认快捷键与参数

| 项目 | 默认值 | 说明 |
| --- | --- | --- |
| 截屏翻译快捷键 | `Ctrl+Alt+T` | 支持 `Ctrl/Alt/Shift/Win` + `A–Z / 0–9 / F1–F12` |
| 主窗提交翻译 | `Ctrl+Enter` | 译文支持流式输出与中断 |
| 拖选 / 悬停取词 | 默认关闭 | 主窗底栏或系统托盘随时独立开关 |
| 模型空闲释放 | `120` 秒 | 可调范围 `10–3600` 秒 |
| OCR 进程空闲释放 | `15` 秒 | 可调范围 `0–300` 秒 |
| 本机 API 地址 | `127.0.0.1:17863` | 仅监听本机回环，需 Bearer API Key |

### 设置面板说明

- **常规**：关闭主窗口行为（最小化到托盘 / 直接退出）、开机自启动登记与修复。
- **取词与截图**：全局快捷键录制与验证、立即截图、拖选/悬停取词开关、默认目标语言、OCR 预加载、空闲释放与排除应用列表。
- **模型与性能**：在程序同级 `models/` 与外部自定义目录之间只读切换、候选模型重新扫描与校验、推理设备（自动 / 强制 GPU / 仅 CPU）、空闲释放与启动超时。
- **本机 API**：启停开关、纯数字端口应用、最大排队请求数（上限 12）、速率限制、掩码 API Key 复制/轮换、客户端接入信息与 Allowed Origins 白名单。
- **外观**：主题模式（跟随系统 / 浅色 / 深色）、强调色（品牌靛蓝 / 系统）、窗口材质（Mica / 纯色底面）、减少动画。
- **诊断与关于**：版本与构建元数据、离线 OCR 状态与自检、脱敏运行日志筛选、诊断报告预览与复制。

---

## 隐私与安全

- **全程本地离线**：翻译推理、划词读取与 OCR 识别均在本机完成，不向外部云端发送原文、译文或截图。
- **不主动落盘**：原文、译文与截图图像不写入磁盘或浏览器存储；系统锁屏时自动清空所有悬浮卡片、主窗草稿与桌面缓存。
- **密钥与 API 安全**：本机 API 仅绑定 `127.0.0.1`，Bearer 密钥由当前用户 Windows DPAPI 保护；日志自动脱敏，不记录密钥明文与翻译正文；Allowed Origins 禁止通配符 `*`。
- **普通权限运行**：不请求管理员权限，不安装内核驱动。
- **配置路径**：`%LOCALAPPDATA%\ScreenTranslate\settings.json`（损坏或未来版本配置会自动备份为 `.bak` 防止误覆盖）。

---

## 卸载方法

1. 通过 Windows「设置 → 应用 → 已安装的应用」或安装目录下的卸载程序卸载 **ScreenTranslate**（卸载不会删除你指定的外部模型目录）。
2. 如需彻底清理配置与日志，可手动删除 `%LOCALAPPDATA%\ScreenTranslate\`。
3. 便携版用户退出软件后直接删除程序目录即可。

---

## 目录结构（源码）

```text
apps/
  host/         # 主程序入口、窗口资源与清单
  ocr_worker/   # 独立离线 OCR 子进程入口
src/
  domain/       # 纯 C++20 领域模型（翻译、缓存、布局、日志、设置契约）
  application/  # 模型生命周期、OCR 管理与翻译调度协调器
  translation/  # 提示词构造、无损智能分块与 OpenAI 协议编解码
  adapters/     # llama.cpp 客户端、本机 HTTP API、JSON/DPAPI 存储、日志与 UI 桥接
  platform/     # Windows WGC 截图、热键、取词、UIA、托盘、DirectComposition 卡片与 WebView2 宿主
ui/web/         # React 19 + TypeScript + Vite 前端界面与视觉回归测试
contracts/      # 主窗与宿主通信协议 schema（protocol_v1.json）
design/         # 统一视觉设计令牌（tokens.json）
scripts/        # 一键模型下载器、CUDA 加速包下载器与开发辅助脚本
packaging/      # Inno Setup 安装脚本、便携打包、源码打包与第三方许可声明
tests/          # C++ 单元测试与协议契约夹具
```

---

## 第三方组件与说明

完整组件清单与许可声明详见 [packaging/THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md)（安装后位于安装目录 `licenses/`）：

- [Tencent HY-MT3-1.8B-GGUF](https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF)（使用前请查阅上游模型卡许可条款）
- [llama.cpp & GGML](https://github.com/ggml-org/llama.cpp)（MIT License）
- [RapidOCR / PP-OCRv6 small](https://www.modelscope.cn/models/RapidAI/RapidOCR)（Apache-2.0）
- [ONNX Runtime](https://github.com/microsoft/onnxruntime)（MIT License）
- [Boost](https://www.boost.org/)（BSL-1.0）、[WIL](https://github.com/microsoft/wil)（MIT）、[React](https://react.dev/)（MIT）、[React Aria](https://react-spectrum.adobe.com/react-aria/)（Apache-2.0）
- NVIDIA CUDA Runtime & cuBLAS（按需下载，遵循 NVIDIA CUDA Toolkit EULA）

欢迎提交 Issue 或 PR 反馈不同应用兼容性、多屏 DPI 与翻译体验建议！

---

## English Overview & Quick Start

**ScreenTranslate v0.1.0** is a native Windows x64 offline translation tool powered by **C++20 + Direct2D/DirectComposition + WebView2 / React 19**, pairing a local **llama.cpp** backend (`Hy-MT3-1.8B-Q8_0.gguf`) with offline **PP-OCRv6 small** OCR.

### Key Highlights
- **Main Window Translator**: Auto-detect source language and translate across 9 languages with streaming output, lossless chunking (up to 256 KiB UTF-8), and `Ctrl+Enter` submit.
- **Screenshot OCR Translation**: Press `Ctrl+Alt+T` to capture any region via WGC, recognize text offline in `OcrWorker.exe`, preload the model concurrently, and display translations in a native DirectComposition floating card.
- **Selection & Hover Lookup**: Off by default; toggle independently from the tray or bottom bar, backed by an in-memory LRU cache and app exclusion list.
- **Local OpenAI-Compatible API**: Enabled by default on loopback `127.0.0.1:17863` with DPAPI-protected Bearer authentication — works directly with browser extensions such as Immersive Translate.
- **Lightweight Installer & On-Demand Downloads**: The installer is only **`42.20 MiB`** (no bundled LLM or CUDA DLLs). Use **`下载翻译模型.cmd`** (`scripts/download_model.ps1`) to auto-probe ModelScope / HF-Mirror / Hugging Face and download `Hy-MT3-1.8B-Q8_0.gguf` with resume + SHA-256 verification. NVIDIA GPU users can optionally run **`启用GPU加速(CUDA).cmd`** (`scripts/download_cuda.ps1`) to fetch the matching CUDA 13.5 DLLs from `ggml-org/llama.cpp` `b13361`.

### Quick Start
1. Download **`ScreenTranslate-Setup-0.1.0-x64.exe`** from [Releases](../../releases) and run it (no admin privileges required).
2. Run **`下载翻译模型.cmd`** (or check it at the end of setup) to download the 1.8B translation model.
3. *(Optional, NVIDIA GPU)* Run **`启用GPU加速(CUDA).cmd`** to enable CUDA 13.5 GPU acceleration.
4. Launch **ScreenTranslate** and press `Ctrl+Alt+T` for screenshot translation or `Ctrl+Enter` in the main window.
