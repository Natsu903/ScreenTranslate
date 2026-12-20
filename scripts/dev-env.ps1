# Helper script to run CMake/Ninja/CTest with VS 2026 x64 environment in PowerShell 5.1
param(
    [Parameter(Mandatory = $true)]
    [string]$Command
)

$vcvars = "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) {
    Write-Error "vcvars64.bat not found at $vcvars"
    exit 1
}

cmd /c "call `"$vcvars`" && $Command"
exit $LASTEXITCODE
