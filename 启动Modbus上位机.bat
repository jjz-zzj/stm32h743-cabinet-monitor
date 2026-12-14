@echo off
chcp 65001 >nul
title Modbus RTU Master Console (COM18)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0modbus_master.ps1"
pause
