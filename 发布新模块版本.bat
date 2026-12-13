@echo off
chcp 65001 >nul
title 发布 STM32H743 新模块正式版本 (打 Tag 并推送 GitHub)
powershell -ExecutionPolicy Bypass -File "%~dp0release_module_version.ps1"
pause
