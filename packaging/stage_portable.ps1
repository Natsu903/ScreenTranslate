param(
    [string]$BuildDir = "out/build/windows-x64-release",
    [string]$StageDir = "out/stage/ScreenTranslate",
    [string]$TranslateRoot = "E:\ai项目\translate",
    [string]$Version = "0.1.0",
    [switch]$SkipCmakeInstall
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }
$stagePath = if ([System.IO.Path]::IsPathRooted($StageDir)) { $StageDir } else { Join-Path $repoRoot $StageDir }

if (-not $SkipCmakeInstall) {
    $webStage = Join-Path $stagePath "ui\web"
    if (Test-Path $webStage) {
        Remove-Item -Recurse -Force $webStage
    }
    $vcvars = "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $vcvars)) {
        throw "vcvars64.bat not found at $vcvars"
    }
    $cmd = "call `"$vcvars`" && cmake --install `"$buildPath`" --prefix `"$stagePath`""
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) {
        throw "cmake --install failed with exit code $LASTEXITCODE"
    }
}

# Verify core staged binaries & web UI
$exePath = Join-Path $stagePath "ScreenTranslate.exe"
$manifestWeb = Join-Path $stagePath "ui\web\.vite\manifest.json"
if (-not (Test-Path $exePath)) { throw "Missing $exePath" }
if (-not (Test-Path $manifestWeb)) { throw "Missing $manifestWeb" }

# 1. Stage Hy-MT3-1.8B-Q8_0.gguf with SHA-256 verification
$expectedModelSha = "03e246991a57d31fe01ac203331e032eabd327ffd0098e570411b811f6119af8"
$srcModel = Join-Path $TranslateRoot "models\Hy-MT3-1.8B-Q8_0.gguf"
$dstModelsDir = Join-Path $stagePath "models"
$dstModel = Join-Path $dstModelsDir "Hy-MT3-1.8B-Q8_0.gguf"
New-Item -ItemType Directory -Force -Path $dstModelsDir | Out-Null

if (-not (Test-Path $srcModel)) {
    throw "Source model not found: $srcModel"
}
$needCopyModel = $true
if (Test-Path $dstModel) {
    $dstLen = (Get-Item $dstModel).Length
    $srcLen = (Get-Item $srcModel).Length
    if ($dstLen -eq $srcLen) {
        $existingHash = (Get-FileHash -Path $dstModel -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($existingHash -eq $expectedModelSha) {
            $needCopyModel = $false
        }
    }
}
if ($needCopyModel) {
    Copy-Item -Path $srcModel -Destination $dstModel -Force
    $copiedHash = (Get-FileHash -Path $dstModel -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($copiedHash -ne $expectedModelSha) {
        throw "Model SHA-256 mismatch: expected $expectedModelSha, got $copiedHash"
    }
}

# 2. Stage minimal verified GPU + CPU llama.cpp runtime subset (clean stale files first)
$srcLlamaDir = Join-Path $TranslateRoot "bin\llama"
$dstLlamaDir = Join-Path $stagePath "runtime\llama"
if (Test-Path $dstLlamaDir) {
    Remove-Item -Recurse -Force $dstLlamaDir
}
New-Item -ItemType Directory -Force -Path $dstLlamaDir | Out-Null

$llamaPatterns = @(
    "llama-server.exe",
    "llama-server-impl.dll",
    "llama-common.dll",
    "llama.dll",
    "mtmd.dll",
    "ggml.dll",
    "ggml-base.dll",
    "ggml-cuda.dll",
    "ggml-cpu-*.dll",
    "libomp.dll",
    "cudart64_13.dll",
    "cublas64_13.dll",
    "cublasLt64_13.dll",
    "LICENSE-LLVM-OpenMP"
)

foreach ($pattern in $llamaPatterns) {
    $matches = Get-ChildItem -Path (Join-Path $srcLlamaDir $pattern) -ErrorAction SilentlyContinue
    if (-not $matches) {
        throw "Required llama runtime file matching '$pattern' not found in $srcLlamaDir"
    }
    foreach ($f in $matches) {
        Copy-Item -Path $f.FullName -Destination (Join-Path $dstLlamaDir $f.Name) -Force
    }
}

# 3. Stage OCR runtime & winning PP-OCRv6 small models
$dstOcrDir = Join-Path $stagePath "runtime\ocr"
New-Item -ItemType Directory -Force -Path $dstOcrDir | Out-Null

$ocrModels = @(
    @{ Name = "PP-OCRv6_det_small.onnx"; Sha256 = "090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f" },
    @{ Name = "PP-OCRv6_rec_small.onnx"; Sha256 = "6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884" }
)
foreach ($m in $ocrModels) {
    $srcOcrModel = Join-Path $repoRoot ("third_party\ocr_models\" + $m.Name)
    $dstOcrModel = Join-Path $dstOcrDir $m.Name
    if (-not (Test-Path $srcOcrModel)) {
        throw "Missing OCR model: $srcOcrModel"
    }
    Copy-Item -Path $srcOcrModel -Destination $dstOcrModel -Force
    $actualSha = (Get-FileHash -Path $dstOcrModel -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualSha -ne $m.Sha256) {
        throw "OCR model SHA-256 mismatch for $($m.Name): expected $($m.Sha256), got $actualSha"
    }
}
if (-not (Test-Path (Join-Path $dstOcrDir "OcrWorker.exe"))) {
    throw "Missing OcrWorker.exe in $dstOcrDir"
}
if (-not (Test-Path (Join-Path $dstOcrDir "onnxruntime.dll"))) {
    throw "Missing onnxruntime.dll in $dstOcrDir"
}

# 4. Stage licenses
$dstLicDir = Join-Path $stagePath "licenses"
New-Item -ItemType Directory -Force -Path $dstLicDir | Out-Null
Copy-Item -Path (Join-Path $PSScriptRoot "THIRD_PARTY_NOTICES.md") -Destination (Join-Path $dstLicDir "THIRD_PARTY_NOTICES.md") -Force
Copy-Item -Path (Join-Path $srcLlamaDir "LICENSE-LLVM-OpenMP") -Destination (Join-Path $dstLicDir "LICENSE-LLVM-OpenMP") -Force

# 5. Generate assets.manifest.json (UTF-8 without BOM)
$gitCommit = "unknown"
$gitCommitFull = "unknown"
$gitDirty = $false
try {
    $shortRaw = git -C $repoRoot rev-parse --short=12 HEAD 2>$null
    if ($LASTEXITCODE -eq 0 -and $shortRaw) {
        $gitCommit = $shortRaw.Trim()
    }
    $fullRaw = git -C $repoRoot rev-parse HEAD 2>$null
    if ($LASTEXITCODE -eq 0 -and $fullRaw) {
        $gitCommitFull = $fullRaw.Trim()
    }
    $statusRaw = git -C $repoRoot status --porcelain 2>$null
    if ($LASTEXITCODE -eq 0 -and $statusRaw) {
        $gitDirty = $true
    }
} catch {}

$webBuildId = "missing"
if (Test-Path $manifestWeb) {
    $webSha = (Get-FileHash -Path $manifestWeb -Algorithm SHA256).Hash.ToLowerInvariant()
    $webBuildId = $webSha.Substring(0, 12)
}

$filesList = Get-ChildItem -Path $stagePath -Recurse -File | Where-Object {
    $_.Name -ne "assets.manifest.json"
} | Sort-Object FullName

$manifestEntries = @()
foreach ($file in $filesList) {
    $rel = $file.FullName.Substring($stagePath.Length).TrimStart('\', '/').Replace('\', '/')
    $sha = (Get-FileHash -Path $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifestEntries += [ordered]@{
        path = $rel
        sizeBytes = $file.Length
        sha256 = $sha
    }
}

$manifestObj = [ordered]@{
    schemaVersion = 1
    product = "ScreenTranslate"
    version = $Version
    gitCommit = $gitCommit
    gitCommitFull = $gitCommitFull
    gitDirty = $gitDirty
    webBuildId = $webBuildId
    buildDir = $BuildDir.Replace('\', '/')
    generatedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    fileCount = $manifestEntries.Count
    files = $manifestEntries
}

$manifestJson = $manifestObj | ConvertTo-Json -Depth 5
$manifestOut = Join-Path $stagePath "assets.manifest.json"
[System.IO.File]::WriteAllText($manifestOut, $manifestJson, [System.Text.UTF8Encoding]::new($false))

Write-Output "Staged ScreenTranslate ($($manifestEntries.Count) files) at $stagePath"
