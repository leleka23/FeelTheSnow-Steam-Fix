@echo off
title Feel The Snow - PLAY (fast)
setlocal
rem Fast launch: vsync off + tight frame timing. No Python needed.
rem Requires the one-time patch ("PATCH game (run once).cmd") to be applied.
set "LOCAL=%~dp0Feel The Snow\FeelTheSnow.exe"
if exist "%LOCAL%" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\patch_ftsn.ps1" -Launch -Exe "%LOCAL%"
) else (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\patch_ftsn.ps1" -Launch
)
