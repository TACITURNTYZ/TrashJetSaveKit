@echo off
chcp 65001 >nul
title ALL PASSENGERS BUCKLE UP - SaveKit Install
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\install.ps1" %*
echo.
pause
