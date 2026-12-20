@echo off
chcp 65001 >nul
setlocal
set "SCRIPT_DIR=%~dp0"
if exist "%SCRIPT_DIR%scripts\download_model.ps1" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%scripts\download_model.ps1" %*
) else if exist "%SCRIPT_DIR%download_model.ps1" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%download_model.ps1" %*
) else (
  echo [ERROR] download_model.ps1 not found.
  pause
  exit /b 1
)
exit /b %ERRORLEVEL%
