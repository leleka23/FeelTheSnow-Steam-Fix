@echo off
setlocal
cd /d "%~dp0"
title Feel The Snow - Co-op Fix
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\launch.ps1" -NoPause %*
if errorlevel 1 (
  echo.
  pause
)
