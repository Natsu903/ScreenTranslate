<#
.SYNOPSIS
  ScreenTranslate - Optional NVIDIA CUDA 13.5 runtime downloader for GPU acceleration.
.DESCRIPTION
  Downloads the exact matching llama.cpp b13361 Windows x64 CUDA 13.5 official release
  archives, verifies SHA-256 digests, and extracts only the 4 GPU acceleration DLLs
  (cudart64_13.dll, cublas64_13.dll, cublasLt64_13.dll, ggml-cuda.dll) into runtime\llama\.
  Supports resume (.part), custom proxy via HTTPS_PROXY, and cleanup of temp archives.
.PARAMETER LlamaDir
  Target directory for CUDA DLLs. Defaults to <app-root>\runtime\llama.
.PARAMETER CheckOnly
  Only detect NVIDIA GPU and check whether CUDA DLLs are already installed.
.PARAMETER Force
  Re-download and overwrite existing CUDA DLLs.
.PARAMETER NoPause
  Do not wait for Enter at exit.
#>
param(
    [string]$LlamaDir = "",
    [switch]$CheckOnly,
    [switch]$Force,
    [switch]$NoPause
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$LlamaReleaseTag = "b13361"
$Archives = @(
    [ordered]@{
        Name           = "cudart-llama-bin-win-cuda-13.5-x64.zip"
        Url            = "https://github.com/ggml-org/llama.cpp/releases/download/b13361/cudart-llama-bin-win-cuda-13.5-x64.zip"
        ExpectedBytes  = 426314199L
        ExpectedSha256 = "c2bf4cc202bfbaaa7a0b75f5082457c3811326947bb216059b72839d844e9cba"
        ExtractFiles   = @("cudart64_13.dll", "cublas64_13.dll", "cublasLt64_13.dll")
    },
    [ordered]@{
        Name           = "llama-b13361-bin-win-cuda-13.5-x64.zip"
        Url            = "https://github.com/ggml-org/llama.cpp/releases/download/b13361/llama-b13361-bin-win-cuda-13.5-x64.zip"
        ExpectedBytes  = 229057636L
        ExpectedSha256 = "b91b1bb56b675294fa7968fc2e9ba8fec43135a02ae3b4556b0c75cb0d17ddb9"
        ExtractFiles   = @("ggml-cuda.dll")
    }
)
$AllCudaDlls = @("cudart64_13.dll", "cublas64_13.dll", "cublasLt64_13.dll", "ggml-cuda.dll")

function Exit-WithPause([int]$Code) {
    if (-not $NoPause) {
        Write-Host ""
        Read-Host "Press Enter to exit / 按回车键退出" | Out-Null
    }
    exit $Code
}

function Resolve-TargetLlamaDir {
    if (-not [string]::IsNullOrWhiteSpace($LlamaDir)) {
        return $LlamaDir
    }
    $scriptParent = $PSScriptRoot
    if (Test-Path (Join-Path $scriptParent "ScreenTranslate.exe")) {
        return (Join-Path $scriptParent "runtime\llama")
    }
    $appRoot = (Resolve-Path (Join-Path $scriptParent "..")).Path
    return (Join-Path $appRoot "runtime\llama")
}

function Get-NvidiaGpuInfo {
    $names = @()
    try {
        $gpus = Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match "NVIDIA" }
        foreach ($g in $gpus) {
            $names += $g.Name
        }
    } catch {}
    return $names
}

function Test-CudaDllsInstalled([string]$Dir) {
    foreach ($dll in $AllCudaDlls) {
        if (-not (Test-Path (Join-Path $Dir $dll))) {
            return $false
        }
    }
    return $true
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  ScreenTranslate - Optional NVIDIA CUDA 13.5 GPU Add-on" -ForegroundColor Cyan
Write-Host "  (Matches official llama.cpp release $LlamaReleaseTag)" -ForegroundColor Cyan
Write-Host "==========================================================" -ForegroundColor Cyan

$targetDir = Resolve-TargetLlamaDir
Write-Host "Target: $targetDir"

$nvidiaGpus = Get-NvidiaGpuInfo
if ($nvidiaGpus.Count -gt 0) {
    Write-Host "Detected NVIDIA GPU: $($nvidiaGpus -join ', ')" -ForegroundColor Green
} else {
    Write-Host "[INFO] No NVIDIA GPU detected. ScreenTranslate already runs on CPU without this add-on." -ForegroundColor Yellow
}

$installed = Test-CudaDllsInstalled $targetDir
if ($installed) {
    Write-Host "[OK] CUDA 13.5 GPU acceleration DLLs are already installed." -ForegroundColor Green
} else {
    $missing = $AllCudaDlls | Where-Object { -not (Test-Path (Join-Path $targetDir $_)) }
    Write-Host "Missing DLLs: $($missing -join ', ')" -ForegroundColor Yellow
}

if ($CheckOnly) {
    Exit-WithPause 0
}

if ($installed -and -not $Force) {
    Write-Host "Use -Force to re-download and overwrite."
    Exit-WithPause 0
}

if ($nvidiaGpus.Count -eq 0 -and -not $Force) {
    Write-Host ""
    Write-Host "Skipping download because no NVIDIA GPU was detected. Use -Force to download anyway." -ForegroundColor Yellow
    Exit-WithPause 0
}

New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
$tmpDir = Join-Path $targetDir ".cuda_dl_tmp"
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null

# Check free disk space (~1.5 GiB temporary peak)
try {
    $driveRoot = [System.IO.Path]::GetPathRoot((Resolve-Path $targetDir).Path)
    $freeBytes = (New-Object System.IO.DriveInfo($driveRoot)).AvailableFreeSpace
    if ($freeBytes -lt 1.6GB) {
        $freeGiB = [math]::Round($freeBytes / 1GB, 2)
        Write-Host "[ERROR] Insufficient disk space on $driveRoot ($freeGiB GiB free, need ~1.6 GiB peak)." -ForegroundColor Red
        Exit-WithPause 2
    }
} catch {}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$curlAvailable = $null -ne (Get-Command curl.exe -ErrorAction SilentlyContinue)

try {
    foreach ($arc in $Archives) {
        $zipPath = Join-Path $tmpDir $arc.Name
        $partPath = "$zipPath.part"
        Write-Host ""
        Write-Host ("Downloading {0} (~{1} MiB)..." -f $arc.Name, [math]::Round($arc.ExpectedBytes / 1MB, 1)) -ForegroundColor Cyan
        Write-Host "URL: $($arc.Url)" -ForegroundColor DarkGray

        if (-not (Test-Path $zipPath) -or (Get-Item $zipPath).Length -ne $arc.ExpectedBytes) {
            if ($curlAvailable) {
                & curl.exe -L -f --retry 3 --retry-delay 3 --connect-timeout 15 `
                    --continue-at - --output $partPath $arc.Url
                if ($LASTEXITCODE -ne 0) {
                    throw "Failed to download $($arc.Name) (curl exit $LASTEXITCODE). If in mainland China, set HTTPS_PROXY or retry."
                }
            } else {
                $ProgressPreference = "Continue"
                Invoke-WebRequest -Uri $arc.Url -OutFile $partPath -UseBasicParsing
            }
            $actualLen = (Get-Item $partPath).Length
            if ($actualLen -ne $arc.ExpectedBytes) {
                throw "Size mismatch for $($arc.Name): expected $($arc.ExpectedBytes), got $actualLen"
            }
            Move-Item -Path $partPath -Destination $zipPath -Force
        }

        Write-Host "Verifying SHA-256 for $($arc.Name)..." -ForegroundColor Cyan
        $actualSha = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualSha -ne $arc.ExpectedSha256) {
            Remove-Item -Force $zipPath -ErrorAction SilentlyContinue
            throw "SHA-256 mismatch for $($arc.Name): expected $($arc.ExpectedSha256), got $actualSha"
        }
        Write-Host "[OK] SHA-256 verified." -ForegroundColor Green

        Write-Host "Extracting: $($arc.ExtractFiles -join ', ')" -ForegroundColor Cyan
        $zip = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
        try {
            foreach ($dllName in $arc.ExtractFiles) {
                $entry = $zip.Entries | Where-Object { $_.Name -ieq $dllName } | Select-Object -First 1
                if (-not $entry) {
                    throw "Entry '$dllName' not found inside $($arc.Name)"
                }
                $dstDll = Join-Path $targetDir $dllName
                [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $dstDll, $true)
                Write-Host "  -> Installed $dllName" -ForegroundColor Green
            }
        } finally {
            $zip.Dispose()
        }
    }

    Write-Host ""
    Write-Host "Cleaning up temporary archives..." -ForegroundColor Cyan
    Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue

    Write-Host ""
    Write-Host "==========================================================" -ForegroundColor Green
    Write-Host "  SUCCESS! NVIDIA CUDA 13.5 GPU acceleration enabled." -ForegroundColor Green
    Write-Host "  Restart ScreenTranslate (or reload model) to use GPU." -ForegroundColor Green
    Write-Host "==========================================================" -ForegroundColor Green
    Exit-WithPause 0
} catch {
    Write-Host ""
    Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red
    Write-Host "Partial downloads (if any) are preserved in: $tmpDir"
    Exit-WithPause 1
}
