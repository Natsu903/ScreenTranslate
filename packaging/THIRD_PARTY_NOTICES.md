# Third-Party Software Notices

ScreenTranslate incorporates or distributes the following third-party components and models. Refer to each component's respective license terms.

## 1. Native C++ & Runtime Dependencies

- **Microsoft WebView2 SDK / Loader** (`webview2-sdk` 1.0.4370.26, `WebView2LoaderStatic.lib`)
  - Source: NuGet / vcpkg `webview2-sdk`
  - License: Microsoft Software License Terms (WebView2 SDK)
- **Windows Implementation Libraries (WIL)** (`wil` 1.0.260126.7)
  - Source: https://github.com/microsoft/wil
  - License: MIT License
- **Boost C++ Libraries** (`boost-asio`, `boost-beast`, `boost-json` 1.92.0)
  - Source: https://www.boost.org/
  - License: Boost Software License 1.0 (BSL-1.0)
- **GoogleTest** (`gtest` 1.18.0, unit test builds only, not distributed in runtime package)
  - Source: https://github.com/google/googletest
  - License: BSD 3-Clause License
- **stb** (header-only utilities, `2026-08-02`)
  - Source: https://github.com/nothings/stb
  - License: MIT / Public Domain (Unlicense)

## 2. Web UI Dependencies

- **React & React DOM** (19.x)
  - Source: https://react.dev/
  - License: MIT License
- **React Aria Components**
  - Source: https://react-spectrum.adobe.com/react-aria/
  - License: Apache License 2.0
- **Vite** (build-time bundler; bundled assets in `ui/web/`)
  - Source: https://vite.dev/
  - License: MIT License

## 3. Inference Backend (`runtime/llama/`)

- **llama.cpp & GGML** (`llama-server.exe` 1.1.1-dev, build 13361, commit `96ffc6887`, `llama.dll`, `llama-common.dll`, `llama-server-impl.dll`, `mtmd.dll`, `ggml*.dll`)
  - Source: https://github.com/ggml-org/llama.cpp
  - License: MIT License
- **LLVM OpenMP Runtime** (`libomp.dll`, `LICENSE-LLVM-OpenMP`)
  - License: Apache License 2.0 with LLVM Exceptions
- **NVIDIA CUDA Runtime & cuBLAS** (`cudart64_13.dll`, `cublas64_13.dll`, `cublasLt64_13.dll`, CUDA 13)
  - License: NVIDIA CUDA Toolkit End User License Agreement (Redistributable Runtime)

## 4. Offline OCR Runtime & Models (`runtime/ocr/`)

- **ONNX Runtime** (`Microsoft.ML.OnnxRuntime` 1.32.0, `onnxruntime.dll`)
  - Source: https://github.com/microsoft/onnxruntime
  - License: MIT License
- **RapidOCR / PP-OCRv6 small** (`PP-OCRv6_det_small.onnx`, `PP-OCRv6_rec_small.onnx`, RapidOCR `v3.10.0/onnx`)
  - Source: https://www.modelscope.cn/models/RapidAI/RapidOCR
  - License: Apache License 2.0

## 5. Translation Model (`models/`)

- **Tencent HY-MT3-1.8B (GGUF Q8_0)** (`Hy-MT3-1.8B-Q8_0.gguf`)
  - Source: https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF
  - SHA-256: `03e246991a57d31fe01ac203331e032eabd327ffd0098e570411b811f6119af8`
  - License: Tencent Hunyuan / HY-MT Community License (check upstream model card for commercial/redistribution terms)
