param(
    [string]$Version = "0.1.0",
    [string]$OutputDir = "out/release"
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$outputPath = Join-Path $repoRoot $OutputDir
$stagingRoot = Join-Path $outputPath "source_staging"
$pkgName = "ScreenTranslate-$Version-source"
$pkgDir = Join-Path $stagingRoot $pkgName
$zipPath = Join-Path $outputPath "$pkgName.zip"

# Strict exclusion rules for clean GitHub source release
$ExcludeTopLevelDirs = @(
    ".git",
    ".vs",
    "out",
    "build",
    "vcpkg_installed",
    "archive",
    "runtime",
    "third_party"
)

$ExcludeTopLevelFiles = @(
    "OPERATION_CHANGELOG.md"
)

$ExcludeRelativePatterns = @(
    "^ScreenTranslate-.*审计报告.*\.md$",
    "^Windows本地翻译软件开发交接文档.*\.md$",
    "^docs[/\\]M\d+_REPORT\.md$",
    "^ui[/\\]web[/\\]node_modules([/\\]|$)",
    "^ui[/\\]web[/\\]dist([/\\]|$)",
    "^ui[/\\]web[/\\]dist-mock([/\\]|$)",
    "^ui[/\\]web[/\\]test-results([/\\]|$)",
    "^ui[/\\]web[/\\]playwright-report([/\\]|$)",
    "^assets[/\\]icons[/\\]raw([/\\]|$)",
    "(?i)\.gguf$",
    "(?i)\.onnx$",
    "(?i)\.nupkg$",
    "(?i)\.pdb$",
    "(?i)\.user$",
    "(?i)\.suo$",
    "(?i)\.part$",
    "(?i)\.tmp$"
)

Write-Host "[1/3] Collecting clean source tree..." -ForegroundColor Cyan
if (Test-Path $stagingRoot) {
    Remove-Item -Recurse -Force $stagingRoot
}
New-Item -ItemType Directory -Force -Path $pkgDir | Out-Null
New-Item -ItemType Directory -Force -Path $outputPath | Out-Null

$copiedCount = 0
$allFiles = Get-ChildItem -Path $repoRoot -Recurse -File -Force | Sort-Object FullName
foreach ($f in $allFiles) {
    $rel = $f.FullName.Substring($repoRoot.Length).TrimStart('\', '/')
    $segments = $rel -split '[/\\]'
    $topDir = if ($segments.Count -gt 1) { $segments[0] } else { "" }

    if ($topDir -and ($ExcludeTopLevelDirs -contains $topDir)) { continue }
    if (-not $topDir -and ($ExcludeTopLevelFiles -contains $f.Name)) { continue }

    $skip = $false
    foreach ($pat in $ExcludeRelativePatterns) {
        if ($rel -match $pat) {
            $skip = $true
            break
        }
    }
    if ($skip) { continue }

    $dstFile = Join-Path $pkgDir $rel
    $dstParent = Split-Path -Parent $dstFile
    if (-not (Test-Path $dstParent)) {
        New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    }
    Copy-Item -Path $f.FullName -Destination $dstFile -Force
    $copiedCount++
}

Write-Host "Collected $copiedCount clean source files." -ForegroundColor Green

# Safety verification on staging directory
$forbiddenHits = @()
Get-ChildItem -Path $pkgDir -Recurse -File -Force | ForEach-Object {
    $r = $_.FullName.Substring($pkgDir.Length).TrimStart('\', '/')
    if ($r -match '(?i)\.gguf$|\.onnx$|审计报告|交接文档|OPERATION_CHANGELOG|M\d+_REPORT\.md|^archive[/\\]|node_modules') {
        $forbiddenHits += $r
    }
}
if ($forbiddenHits.Count -gt 0) {
    throw "Forbidden files leaked into source staging: $($forbiddenHits -join ', ')"
}

Write-Host "[2/3] Creating ZIP archive..." -ForegroundColor Cyan
if (Test-Path $zipPath) {
    Remove-Item -Force $zipPath
}
$sevenZip = "C:\Program Files\7-Zip\7z.exe"
if (Test-Path $sevenZip) {
    Push-Location $stagingRoot
    try {
        & $sevenZip a -tzip -mx=9 $zipPath $pkgName | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "7z failed with exit code $LASTEXITCODE"
        }
    } finally {
        Pop-Location
    }
} else {
    Compress-Archive -Path $pkgDir -DestinationPath $zipPath -CompressionLevel Optimal
}

Write-Host "[3/3] Cleaning up source staging..." -ForegroundColor Cyan
Remove-Item -Recurse -Force $stagingRoot

$sizeBytes = (Get-Item $zipPath).Length
$sha256 = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$sizeMiB = [math]::Round($sizeBytes / 1MB, 2)
Write-Host "SOURCE_ZIP_OK: $zipPath ($sizeMiB MiB, $copiedCount files, SHA256=$sha256)" -ForegroundColor Green
