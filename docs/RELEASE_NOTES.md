# ScreenTranslate v0.1.1 发布说明

## v0.1.1 更新日志（2026-12-25）

- **彻底修复卸载模型 / 隐藏软件后的显存残留**：
  - 为推理后端增加无锁可重入启动中断机制（`cancel_start()`），在模型加载中触发卸载、取消或退出时可立即终止 `llama-server.exe` 作业树（`TerminateJobObject` + 退出等待），不再等待最长 30 秒加载完成后才回收。
  - 修复 CPU 回退失败分支与 `Failed` 态卸载未调用 `backend_->stop()` 的潜在进程泄漏，修复管道读取线程关闭顺序竞态。
  - 状态映射新增真实的 `stopping`（“正在释放”）态，界面与 `/health` 仅在确认 `llama-server.exe` 进程完全退出、显存归零后才切换为 `unloaded`（“未加载”）。
- **隐藏到托盘极致低占用**：
  - 主窗口最小化或关闭收起至托盘且 WebView2 退出后，自动释放处于空闲态的推理模型（尊重“本次保持加载”与在途任务），并裁剪主程序进程工作集（纯托盘空载工作集约 3 MiB、0 MiB 显存、0 后台推理/WebView 进程）。
- **热加载唤醒提速**：
  - `llama-server` 启用 `--no-warmup` 跳过启动期冗余空推理，并将 `/health` 探活退避上限从 `250ms` 收紧至 `40ms`；桌面短文本跳过 `/apply-template` + `/tokenize` 两次远程 HTTP 往返，在保持空载零显存的前提下显著缩短再次唤醒首字延迟。
- **前端卸载与取消入口补齐**：
  - 顶部模型状态胶囊在“加载中”支持一键“取消加载并释放”；「设置 → 模型与性能」补齐“立即释放模型 / 取消加载并释放 / 完成后释放”按钮与“正在释放显存…”状态提示。

---

## 1. 软件概述

`ScreenTranslate` 是一款基于 **C++20 + Direct2D/DirectComposition 原生瞬时层 + WebView2/React 19** 构建的 Windows x64 本地大模型截屏与划词翻译桌面软件，封装 `Hy-MT3-1.8B-Q8_0.gguf` 与 `PP-OCRv6 small` 离线识别，支持按需加载、空闲自动释放与低闲置资源占用。

## 2. 独立运行目录结构

解压或拷贝 `out/stage/ScreenTranslate/` 至任意可写目录后，直接双击 `ScreenTranslate.exe` 即可运行（依赖 Windows 11 系统预装的 Evergreen WebView2 Runtime）：

- `ScreenTranslate.exe`：唯一主程序入口（延迟加载 D3D11/D2D1/DComp/DWrite，纯后台启动不加载图形与推理库）
- `models/Hy-MT3-1.8B-Q8_0.gguf`：默认翻译模型（亦可在“设置 → 模型与性能”指向外部模型目录只读使用）
- `runtime/llama/`：受控私有 `llama-server.exe` 及 GPU/CPU 动态后端运行库
- `runtime/ocr/`：`OcrWorker.exe`、`onnxruntime.dll` 及 `PP-OCRv6_det_small.onnx` / `PP-OCRv6_rec_small.onnx`
- `ui/web/`：主窗口与设置页前端静态产物
- `licenses/`：第三方开源组件许可与声明
- `assets.manifest.json`：全量发行文件清单与 SHA-256 校验值

## 3. 核心功能与默认约定

- **按需加载与自动释放**：启动软件不加载模型；收到有效翻译请求立即加载，全部任务结束 **120 秒**（可调）后自动回收 `llama-server.exe` 归还显存；`OcrWorker.exe` 空闲 **15 秒**（可调）后自动退出；收起主窗口或最小化自动释放 WebView2 进程组（以 `BrowserProcessExited` 确认）。
- **鼠标取词（默认关闭）**：可在系统托盘或设置中独立开启“拖选翻译”与“悬停取词”，由原生 DirectComposition 卡片展示译文，命中桌面 LRU 内存缓存时不唤醒模型。
- **截图 OCR 翻译**：默认快捷键 `Ctrl+Alt+T`（可在设置中修改），WGC 零拷贝 GPU 静帧框选，识别后自动翻译为简体中文，支持“编辑原文”进入主窗口改字重译。
- **本机 OpenAI 兼容接口（默认开启）**：默认监听 `127.0.0.1:17863`（仅本机回环，按需加载模型），支持 `GET /health`、`GET /v1/models`、`POST /v1/chat/completions`（流式/非流式），Bearer 密钥由当前用户 DPAPI 单独保护。沉浸式翻译可将自定义 URL 设为 `http://127.0.0.1:17863/v1/chat/completions`、自定义模型设为 `Hy-MT3-1.8B-Q8_0`。

## 4. 隐私与回退

- 翻译原文、译文与截图图像均不主动落盘，不写入浏览器存储；锁屏时自动清空桌面缓存与主窗草稿。
- 若需回退或卸载，关闭软件后直接删除程序目录（及可选删除 `%LOCALAPPDATA%\ScreenTranslate\` 配置目录）即可，不会影响外部自定义模型目录。
