@echo off
chcp 65001 >nul
title STM32H743 项目 GitHub 实时同步守护
powershell -ExecutionPolicy Bypass -File "%~dp0实时同步到GitHub.ps1"
pause
