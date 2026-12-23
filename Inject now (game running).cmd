@echo off
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0predict\inject.ps1" -NoLaunch %*
if errorlevel 1 (
  echo.
  pause
)
