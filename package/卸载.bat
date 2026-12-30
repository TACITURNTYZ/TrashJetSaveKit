@echo off
chcp 65001 >nul
title ALL PASSENGERS BUCKLE UP - SaveKit Uninstall
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\uninstall.ps1" %*
echo.
pause