# -*- coding: utf-8 -*-
# 极简串口实时监视器（默认读取 COM17, 115200 波特率）
param(
    [string]$PortName = "COM17",
    [int]$BaudRate = 115200
)

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$port = New-Object System.IO.Ports.SerialPort($PortName, $BaudRate, "None", 8, "One")
$port.Encoding = [System.Text.UTF8Encoding]::new($false)

try {
    $port.Open()
    Write-Host "========================================" -ForegroundColor Cyan
    Write-Host "  已连接 $PortName (波特率: $BaudRate)" -ForegroundColor Green
    Write-Host "  正在实时监听 STM32H743 串口输出..." -ForegroundColor Green
    Write-Host "  按 Ctrl + C 退出监听" -ForegroundColor Yellow
    Write-Host "========================================" -ForegroundColor Cyan
    while ($true) {
        if ($port.BytesToRead -gt 0) {
            $data = $port.ReadExisting()
            Write-Host -NoNewline $data
        }
        Start-Sleep -Milliseconds 30
    }
} catch {
    Write-Host "`n连接失败: $_" -ForegroundColor Red
    Write-Host "提示：请确认是否有其他软件占用了 $PortName，或调试器是否已拔出。" -ForegroundColor Yellow
} finally {
    if ($port.IsOpen) { $port.Close() }
}
