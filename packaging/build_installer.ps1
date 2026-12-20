param(
    [string]$BuildDir = "out/build/windows-x64-release",
    [string]$PortableStageDir = "out/stage/ScreenTranslate",
    [string]$InstallerStageDir = "out/release/installer_staging",
    [string]$OutputDir = "out/release",
    [string]$Version = "0.1.0",
    [switch]$IncludeCuda,
    [switch]$SkipPortableStage
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$portablePath = Join-Path $repoRoot $PortableStageDir
$instStagePath = Join-Path $repoRoot $InstallerStageDir
$outputPath = Join-Path $repoRoot $OutputDir
$cudaDlls = @("cudart64_13.dll", "cublas64_13.dll", "cublasLt64_13.dll", "ggml-cuda.dll")

# 1. Refresh full portable staging dir (ensures latest Release exe + web UI + OCR + llama runtime)
if (-not $SkipPortableStage) {
    Write-Host "[1/4] Refreshing portable staging directory..." -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot "stage_portable.ps1") -BuildDir $BuildDir -StageDir $PortableStageDir -Version $Version
    if ($LASTEXITCODE -ne 0) {
        throw "stage_portable.ps1 failed with exit code $LASTEXITCODE"
    }
}

# 2. Build clean lightweight staging directory for Inno Setup installer (no .gguf; CUDA excluded by default)
Write-Host "[2/4] Preparing lightweight installer staging directory (IncludeCuda=$IncludeCuda)..." -ForegroundColor Cyan
if (Test-Path $instStagePath) {
    Remove-Item -Recurse -Force $instStagePath
}
New-Item -ItemType Directory -Force -Path $instStagePath | Out-Null
New-Item -ItemType Directory -Force -Path $outputPath | Out-Null

# Copy top-level ScreenTranslate.exe
Copy-Item -Path (Join-Path $portablePath "ScreenTranslate.exe") -Destination (Join-Path $instStagePath "ScreenTranslate.exe") -Force

# Copy runtime/, ui/, licenses/ (NO models/*.gguf; exclude CUDA DLLs unless -IncludeCuda)
foreach ($dir in @("runtime", "ui", "licenses")) {
    $src = Join-Path $portablePath $dir
    if (-not (Test-Path $src)) {
        throw "Missing required staging directory: $src"
    }
    Copy-Item -Path $src -Destination (Join-Path $instStagePath $dir) -Recurse -Force
}

if (-not $IncludeCuda) {
    $llamaDir = Join-Path $instStagePath "runtime\llama"
    foreach ($dll in $cudaDlls) {
        $p = Join-Path $llamaDir $dll
        if (Test-Path $p) {
            Remove-Item -Force $p
        }
    }
}

# Create empty models/ with .gitkeep
$modelsDir = Join-Path $instStagePath "models"
New-Item -ItemType Directory -Force -Path $modelsDir | Out-Null
Copy-Item -Path (Join-Path $repoRoot "models\.gitkeep") -Destination (Join-Path $modelsDir ".gitkeep") -Force

# Include model downloader, CUDA add-on downloader, launchers, README, and release notes
$scriptsDst = Join-Path $instStagePath "scripts"
New-Item -ItemType Directory -Force -Path $scriptsDst | Out-Null
Copy-Item -Path (Join-Path $repoRoot "scripts\download_model.ps1") -Destination (Join-Path $scriptsDst "download_model.ps1") -Force
Copy-Item -Path (Join-Path $repoRoot "scripts\download_cuda.ps1") -Destination (Join-Path $scriptsDst "download_cuda.ps1") -Force
Copy-Item -Path (Join-Path $repoRoot "下载翻译模型.cmd") -Destination (Join-Path $instStagePath "下载翻译模型.cmd") -Force
Copy-Item -Path (Join-Path $repoRoot "启用GPU加速(CUDA).cmd") -Destination (Join-Path $instStagePath "启用GPU加速(CUDA).cmd") -Force
Copy-Item -Path (Join-Path $repoRoot "README.md") -Destination (Join-Path $instStagePath "README.md") -Force
if (Test-Path (Join-Path $repoRoot "docs\RELEASE_NOTES.md")) {
    Copy-Item -Path (Join-Path $repoRoot "docs\RELEASE_NOTES.md") -Destination (Join-Path $instStagePath "RELEASE_NOTES.md") -Force
}

# Safety guard: assert zero .gguf files (and zero CUDA DLLs when lightweight)
$ggufFound = Get-ChildItem -Path $instStagePath -Recurse -Filter "*.gguf" -ErrorAction SilentlyContinue
if ($ggufFound) {
    throw "Unexpected .gguf model found in installer staging: $($ggufFound.FullName)"
}
if (-not $IncludeCuda) {
    foreach ($dll in $cudaDlls) {
        $found = Join-Path $instStagePath "runtime\llama\$dll"
        if (Test-Path $found) {
            throw "Unexpected CUDA DLL found in lightweight installer staging: $found"
        }
    }
}

# Regenerate assets.manifest.json accurately matching the installer contents
$gitCommit = "unknown"
$gitDirty = $false
try {
    $shortRaw = git -C $repoRoot rev-parse --short=12 HEAD 2>$null
    if ($LASTEXITCODE -eq 0 -and $shortRaw) { $gitCommit = $shortRaw.Trim() }
    $statusRaw = git -C $repoRoot status --porcelain 2>$null
    if ($LASTEXITCODE -eq 0 -and $statusRaw) { $gitDirty = $true }
} catch {}

$webBuildId = "missing"
$manifestWeb = Join-Path $instStagePath "ui\web\.vite\manifest.json"
if (Test-Path $manifestWeb) {
    $webBuildId = (Get-FileHash -Path $manifestWeb -Algorithm SHA256).Hash.ToLowerInvariant().Substring(0, 12)
}

$filesList = Get-ChildItem -Path $instStagePath -Recurse -File | Where-Object {
    $_.Name -ne "assets.manifest.json"
} | Sort-Object FullName

$manifestEntries = @()
foreach ($file in $filesList) {
    $rel = $file.FullName.Substring($instStagePath.Length).TrimStart('\', '/').Replace('\', '/')
    $sha = (Get-FileHash -Path $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifestEntries += [ordered]@{
        path      = $rel
        sizeBytes = $file.Length
        sha256    = $sha
    }
}

$manifestObj = [ordered]@{
    schemaVersion   = 1
    product         = "ScreenTranslate"
    edition         = if ($IncludeCuda) { "installer-cuda-no-model" } else { "installer-lite-no-model" }
    version         = $Version
    gitCommit       = $gitCommit
    gitDirty        = $gitDirty
    webBuildId      = $webBuildId
    generatedAtUtc  = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    modelDownloaded = $false
    cudaIncluded    = [bool]$IncludeCuda
    fileCount       = $manifestEntries.Count
    files           = $manifestEntries
}
$manifestOut = Join-Path $instStagePath "assets.manifest.json"
[System.IO.File]::WriteAllText($manifestOut, ($manifestObj | ConvertTo-Json -Depth 5), [System.Text.UTF8Encoding]::new($false))

# 3. Locate Inno Setup 6 compiler
Write-Host "[3/4] Compiling Inno Setup installer..." -ForegroundColor Cyan
$isccCandidates = @(
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
)
$iscc = $isccCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) {
    $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($cmd) { $iscc = $cmd.Source }
}
if (-not $iscc) {
    throw "Inno Setup 6 (ISCC.exe) not found."
}

$issPath = Join-Path $PSScriptRoot "ScreenTranslate.iss"
& $iscc `
    "/DAppVersion=$Version" `
    "/DStageDir=$instStagePath" `
    "/DOutputDir=$outputPath" `
    "/DRepoRoot=$repoRoot" `
    $issPath
if ($LASTEXITCODE -ne 0) {
    throw "ISCC failed with exit code $LASTEXITCODE"
}

$installerExe = Join-Path $outputPath "ScreenTranslate-Setup-$Version-x64.exe"
if (-not (Test-Path $installerExe)) {
    throw "Installer output missing: $installerExe"
}

# 4. Compute SHA-256 checksum for GitHub Release upload
Write-Host "[4/4] Generating installer SHA-256..." -ForegroundColor Cyan
$sizeBytes = (Get-Item $installerExe).Length
$sha256 = (Get-FileHash -Path $installerExe -Algorithm SHA256).Hash.ToLowerInvariant()
$sizeMiB = [math]::Round($sizeBytes / 1MB, 2)
Write-Host "INSTALLER_OK: $installerExe ($sizeMiB MiB, SHA256=$sha256)" -ForegroundColor Green
