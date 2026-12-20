<#
.SYNOPSIS
  ScreenTranslate - Auto-probe network mirrors and download Hy-MT3-1.8B-Q8_0.gguf.
.DESCRIPTION
  Checks connectivity and latency/speed against official Tencent Hunyuan GGUF mirrors
  (ModelScope, Hugging Face, HF-Mirror), picks the fastest reachable source, downloads
  with resume support to a .part file, verifies file size and SHA-256, then atomically
  places the model into the target models/ directory.
.PARAMETER ModelDir
  Target directory to store Hy-MT3-1.8B-Q8_0.gguf. Defaults to <app-root>\models.
.PARAMETER Source
  Mirror selection: auto (default), modelscope, huggingface, or hf-mirror.
.PARAMETER ProbeOnly
  Only test network connectivity and rank mirrors without downloading.
.PARAMETER SkipSha256
  Skip SHA-256 verification (not recommended).
.PARAMETER Force
  Re-download even if a valid model file already exists.
.PARAMETER NoPause
  Do not wait for Enter at exit (useful for automated runs).
#>
param(
    [string]$ModelDir = "",
    [ValidateSet("auto", "modelscope", "huggingface", "hf-mirror")]
    [string]$Source = "auto",
    [switch]$ProbeOnly,
    [switch]$SkipSha256,
    [switch]$Force,
    [switch]$NoPause
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$ModelFileName = "Hy-MT3-1.8B-Q8_0.gguf"
$ExpectedBytes = 1908528448L
$ExpectedSha256 = "03e246991a57d31fe01ac203331e032eabd327ffd0098e570411b811f6119af8"

$Mirrors = @(
    [ordered]@{
        Id    = "modelscope"
        Label = "ModelScope (CN recommended)"
        Url   = "https://modelscope.cn/models/Tencent-Hunyuan/Hy-MT3-1.8B-GGUF/resolve/master/Hy-MT3-1.8B-Q8_0.gguf"
    },
    [ordered]@{
        Id    = "hf-mirror"
        Label = "HF-Mirror (CN mirror)"
        Url   = "https://hf-mirror.com/tencent/Hy-MT3-1.8B-GGUF/resolve/main/Hy-MT3-1.8B-Q8_0.gguf"
    },
    [ordered]@{
        Id    = "huggingface"
        Label = "Hugging Face (Official)"
        Url   = "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/main/Hy-MT3-1.8B-Q8_0.gguf"
    }
)

function Exit-WithPause([int]$Code) {
    if (-not $NoPause) {
        Write-Host ""
        Read-Host "Press Enter to exit / 按回车键退出" | Out-Null
    }
    exit $Code
}

function Resolve-TargetModelDir {
    if (-not [string]::IsNullOrWhiteSpace($ModelDir)) {
        return $ModelDir
    }
    # If located next to ScreenTranslate.exe, use .\models
    $scriptParent = $PSScriptRoot
    if (Test-Path (Join-Path $scriptParent "ScreenTranslate.exe")) {
        return (Join-Path $scriptParent "models")
    }
    # Otherwise assume scripts\ subdirectory under app/repo root
    $repoOrAppRoot = (Resolve-Path (Join-Path $scriptParent "..")).Path
    return (Join-Path $repoOrAppRoot "models")
}

function Test-CurlAvailable {
    return $null -ne (Get-Command curl.exe -ErrorAction SilentlyContinue)
}

function Test-MirrorProbe([hashtable]$Mirror) {
    $tmpProbe = [System.IO.Path]::GetTempFileName()
    try {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        if (Test-CurlAvailable) {
            # Request the first 256 KiB to measure real CDN connectivity and throughput.
            $curlOut = & curl.exe -L -s -S --max-time 10 --connect-timeout 5 `
                -r "0-262143" -o $tmpProbe `
                -w "%{http_code}|%{size_download}|%{time_total}" `
                $Mirror.Url 2>&1
            $exitCode = $LASTEXITCODE
            $sw.Stop()
            $metaLine = ($curlOut | Select-Object -Last 1).ToString()
            $parts = $metaLine.Split('|')
            $httpCode = 0
            $bytes = 0L
            $secs = $sw.Elapsed.TotalSeconds
            if ($parts.Count -ge 3) {
                [void][int]::TryParse($parts[0], [ref]$httpCode)
                [void][long]::TryParse($parts[1], [ref]$bytes)
                $parsedSecs = 0.0
                if ([double]::TryParse($parts[2], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$parsedSecs) -and $parsedSecs -gt 0.01) {
                    $secs = $parsedSecs
                }
            }
            $ok = ($exitCode -eq 0) -and ($httpCode -eq 200 -or $httpCode -eq 206) -and ($bytes -gt 0)
            $kbps = if ($ok -and $secs -gt 0) { [math]::Round(($bytes / 1024.0) / $secs, 1) } else { 0.0 }
            return [pscustomobject]@{
                Id        = $Mirror.Id
                Label     = $Mirror.Label
                Url       = $Mirror.Url
                Reachable = $ok
                HttpCode  = $httpCode
                Bytes     = $bytes
                Seconds   = [math]::Round($secs, 2)
                SpeedKBps = $kbps
                Detail    = if ($ok) { "OK" } else { "HTTP $httpCode (curl exit $exitCode)" }
            }
        } else {
            # Fallback for older Windows without curl.exe
            $req = [System.Net.HttpWebRequest]::Create($Mirror.Url)
            $req.Timeout = 8000
            $req.AllowAutoRedirect = $true
            $req.AddRange(0, 65535)
            $resp = $req.GetResponse()
            $stream = $resp.GetResponseStream()
            $buf = New-Object byte[] 8192
            $total = 0L
            while ($true) {
                $n = $stream.Read($buf, 0, $buf.Length)
                if ($n -le 0) { break }
                $total += $n
                if ($total -ge 65536) { break }
            }
            $stream.Close()
            $resp.Close()
            $sw.Stop()
            $secs = [math]::Max(0.01, $sw.Elapsed.TotalSeconds)
            $kbps = [math]::Round(($total / 1024.0) / $secs, 1)
            return [pscustomobject]@{
                Id        = $Mirror.Id
                Label     = $Mirror.Label
                Url       = $Mirror.Url
                Reachable = ($total -gt 0)
                HttpCode  = [int]$resp.StatusCode
                Bytes     = $total
                Seconds   = [math]::Round($secs, 2)
                SpeedKBps = $kbps
                Detail    = "OK"
            }
        }
    } catch {
        return [pscustomobject]@{
            Id        = $Mirror.Id
            Label     = $Mirror.Label
            Url       = $Mirror.Url
            Reachable = $false
            HttpCode  = 0
            Bytes     = 0L
            Seconds   = 0.0
            SpeedKBps = 0.0
            Detail    = $_.Exception.Message
        }
    } finally {
        if (Test-Path $tmpProbe) {
            Remove-Item -Force $tmpProbe -ErrorAction SilentlyContinue
        }
    }
}

function Invoke-ModelDownload([string]$Url, [string]$PartPath) {
    if (Test-CurlAvailable) {
        # --continue-at - enables resume if a previous attempt was interrupted
        & curl.exe -L -f --retry 3 --retry-delay 3 --connect-timeout 15 `
            --continue-at - --output $PartPath $Url
        return ($LASTEXITCODE -eq 0)
    }

    Write-Host "curl.exe not found, using built-in downloader (no resume support)..." -ForegroundColor Yellow
    $ProgressPreference = "Continue"
    Invoke-WebRequest -Uri $Url -OutFile $PartPath -UseBasicParsing
    return (Test-Path $PartPath)
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  ScreenTranslate - Hy-MT3-1.8B-Q8_0.gguf Model Downloader" -ForegroundColor Cyan
Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "Model : $ModelFileName (~1.78 GiB / $ExpectedBytes bytes)"
Write-Host "SHA256: $ExpectedSha256"

$targetDir = Resolve-TargetModelDir
$targetPath = Join-Path $targetDir $ModelFileName
$partPath = "$targetPath.part"
Write-Host "Target: $targetPath"
Write-Host ""

if (-not $ProbeOnly -and -not $Force -and (Test-Path $targetPath)) {
    $existingLen = (Get-Item $targetPath).Length
    if ($existingLen -eq $ExpectedBytes) {
        if ($SkipSha256) {
            Write-Host "[OK] Model already exists with matching size. Use -Force to re-download." -ForegroundColor Green
            Exit-WithPause 0
        }
        Write-Host "Existing model detected, verifying SHA-256..." -ForegroundColor Yellow
        $existingSha = (Get-FileHash -Path $targetPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($existingSha -eq $ExpectedSha256) {
            Write-Host "[OK] Existing model passed SHA-256 verification. No download needed." -ForegroundColor Green
            Exit-WithPause 0
        }
        Write-Host "[WARN] Existing model SHA-256 mismatch ($existingSha). Will re-download." -ForegroundColor Yellow
    } else {
        Write-Host "[WARN] Existing file size mismatch ($existingLen != $ExpectedBytes). Will re-download." -ForegroundColor Yellow
    }
}

# Build mirror list
$candidateMirrors = if ($Source -eq "auto") {
    $Mirrors
} else {
    @($Mirrors | Where-Object { $_.Id -eq $Source })
}

Write-Host "Probing network connectivity and mirror speed..." -ForegroundColor Cyan
$results = @()
foreach ($m in $candidateMirrors) {
    Write-Host -NoNewline ("  Testing {0,-28} ... " -f $m.Label)
    $res = Test-MirrorProbe $m
    $results += $res
    if ($res.Reachable) {
        Write-Host ("OK ({0}s, {1} KB/s)" -f $res.Seconds, $res.SpeedKBps) -ForegroundColor Green
    } else {
        Write-Host ("FAIL ({0})" -f $res.Detail) -ForegroundColor Red
    }
}

$reachable = @($results | Where-Object { $_.Reachable } | Sort-Object -Property SpeedKBps -Descending)
Write-Host ""

if ($reachable.Count -eq 0) {
    Write-Host "[ERROR] None of the model mirrors could be reached." -ForegroundColor Red
    Write-Host "Tips:"
    Write-Host "  1. Check your internet connection, firewall, or proxy settings (HTTPS_PROXY)."
    Write-Host "  2. If using a proxy, retry in PowerShell after setting `$env:HTTPS_PROXY='http://127.0.0.1:7890'."
    Write-Host "  3. Or manually download $ModelFileName and place it in: $targetDir"
    Exit-WithPause 1
}

Write-Host "Mirror ranking (fastest first):" -ForegroundColor Cyan
$rank = 1
foreach ($r in $reachable) {
    Write-Host ("  #{0} {1,-28} {2,8} KB/s  ({3}s)" -f $rank, $r.Label, $r.SpeedKBps, $r.Seconds)
    $rank++
}

if ($ProbeOnly) {
    Write-Host ""
    Write-Host "[OK] Probe complete. Best mirror: $($reachable[0].Id) ($($reachable[0].Label))" -ForegroundColor Green
    Exit-WithPause 0
}

# Check disk space (~2.2 GiB free recommended)
New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
try {
    $driveRoot = [System.IO.Path]::GetPathRoot((Resolve-Path $targetDir).Path)
    $driveInfo = New-Object System.IO.DriveInfo($driveRoot)
    $freeBytes = $driveInfo.AvailableFreeSpace
    $minNeeded = [long]($ExpectedBytes + 200MB)
    if ($freeBytes -lt $minNeeded) {
        $freeGiB = [math]::Round($freeBytes / 1GB, 2)
        Write-Host "[ERROR] Insufficient disk space on $driveRoot ($freeGiB GiB free, need at least ~2.0 GiB)." -ForegroundColor Red
        Exit-WithPause 2
    }
} catch {}

if ($Force -and (Test-Path $partPath)) {
    Remove-Item -Force $partPath -ErrorAction SilentlyContinue
}

$downloaded = $false
foreach ($mirror in $reachable) {
    Write-Host ""
    Write-Host "Downloading from: $($mirror.Label)" -ForegroundColor Cyan
    Write-Host "URL: $($mirror.Url)" -ForegroundColor DarkGray
    Write-Host "If interrupted, simply run this script again to resume." -ForegroundColor DarkGray
    Write-Host ""

    try {
        if (Invoke-ModelDownload -Url $mirror.Url -PartPath $partPath) {
            if (Test-Path $partPath) {
                $partLen = (Get-Item $partPath).Length
                if ($partLen -eq $ExpectedBytes) {
                    $downloaded = $true
                    break
                }
                Write-Host "[WARN] Downloaded size mismatch ($partLen != $ExpectedBytes). Trying next mirror..." -ForegroundColor Yellow
                Remove-Item -Force $partPath -ErrorAction SilentlyContinue
            }
        } else {
            Write-Host "[WARN] Download from $($mirror.Id) failed. Trying next mirror..." -ForegroundColor Yellow
        }
    } catch {
        Write-Host "[WARN] Error from $($mirror.Id): $($_.Exception.Message). Trying next mirror..." -ForegroundColor Yellow
    }
}

if (-not $downloaded) {
    Write-Host ""
    Write-Host "[ERROR] All reachable mirrors failed to finish the download." -ForegroundColor Red
    Write-Host "Partial file (if any) kept at: $partPath"
    Exit-WithPause 3
}

if (-not $SkipSha256) {
    Write-Host ""
    Write-Host "Verifying SHA-256 checksum (takes a few seconds)..." -ForegroundColor Cyan
    $actualSha = (Get-FileHash -Path $partPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualSha -ne $ExpectedSha256) {
        Write-Host "[ERROR] SHA-256 mismatch!" -ForegroundColor Red
        Write-Host "  Expected: $ExpectedSha256"
        Write-Host "  Actual  : $actualSha"
        Write-Host "Removing corrupted file: $partPath"
        Remove-Item -Force $partPath -ErrorAction SilentlyContinue
        Exit-WithPause 4
    }
    Write-Host "[OK] SHA-256 verified." -ForegroundColor Green
}

if (Test-Path $targetPath) {
    Remove-Item -Force $targetPath
}
Move-Item -Path $partPath -Destination $targetPath -Force

Write-Host ""
Write-Host "==========================================================" -ForegroundColor Green
Write-Host "  SUCCESS! Model saved to:" -ForegroundColor Green
Write-Host "  $targetPath" -ForegroundColor Green
Write-Host "  You can now open ScreenTranslate and start translating." -ForegroundColor Green
Write-Host "==========================================================" -ForegroundColor Green
Exit-WithPause 0
