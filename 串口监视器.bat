@echo off
chcp 65001 >nul
powershell -ExecutionPolicy Bypass -File "%~dp0串口监视器.ps1"
pause
