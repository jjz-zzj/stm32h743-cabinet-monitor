# -*- coding: utf-8 -*-
<#
.SYNOPSIS
    工业机柜监护系统 · 电脑端 Modbus RTU 主站测控工具 (默认连接 CH340G COM18, 9600bps)
#>

param(
    [string]$PortName = "COM18",
    [int]$BaudRate = 9600
)

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)

function Get-ModbusCRC16([byte[]]$Data, [int]$Len) {
    [uint16]$crc = 0xFFFF
    for ($i = 0; $i -lt $Len; $i++) {
        $crc = $crc -bxor [uint16]$Data[$i]
        for ($j = 0; $j -lt 8; $j++) {
            if (($crc -band 0x0001) -ne 0) {
                $crc = ($crc -shr 1) -bxor 0xA001
            } else {
                $crc = $crc -shr 1
            }
        }
    }
    return $crc
}

function Format-Hex([byte[]]$Bytes) {
    return ($Bytes | ForEach-Object { "{0:X2}" -f $_ }) -join " "
}

function Send-ModbusFrame($Port, [byte[]]$Payload) {
    $crc = Get-ModbusCRC16 $Payload $Payload.Length
    [byte[]]$frame = New-Object byte[] ($Payload.Length + 2)
    [Array]::Copy($Payload, $frame, $Payload.Length)
    $frame[$Payload.Length]     = [byte]($crc -band 0xFF)        # CRC 低字节在前
    $frame[$Payload.Length + 1] = [byte](($crc -shr 8) -band 0xFF) # CRC 高字节在后

    $Port.DiscardInBuffer()
    Write-Host "  [TX 发送] $(Format-Hex $frame)" -ForegroundColor Cyan
    $Port.Write($frame, 0, $frame.Length)

    Start-Sleep -Milliseconds 120
    $avail = $Port.BytesToRead
    if ($avail -le 0) {
        Start-Sleep -Milliseconds 150
        $avail = $Port.BytesToRead
    }
    if ($avail -le 0) {
        Write-Host "  [RX 超时] 未收到从机回复！(请检查 CH340G TXD↔D6 / RXD↔D5 / GND 接线及波特率 9600)" -ForegroundColor Red
        return $null
    }

    [byte[]]$rx = New-Object byte[] $avail
    $readCnt = $Port.Read($rx, 0, $avail)
    if ($readCnt -lt 5) {
        Write-Host "  [RX 异常] 字节数过短: $(Format-Hex $rx)" -ForegroundColor Red
        return $null
    }

    Write-Host "  [RX 接收] $(Format-Hex $rx)" -ForegroundColor Green

    # 校验返回帧 CRC-16
    $calcCrc = Get-ModbusCRC16 $rx ($readCnt - 2)
    $rxCrc   = [uint16]$rx[$readCnt - 2] -bor ([uint16]$rx[$readCnt - 1] -shl 8)
    if ($calcCrc -ne $rxCrc) {
        Write-Host "  [CRC 失败] 计算值=0x$("{0:X4}" -f $calcCrc), 收到=0x$("{0:X4}" -f $rxCrc)" -ForegroundColor Red
        return $null
    }
    return $rx
}

$port = New-Object System.IO.Ports.SerialPort($PortName, $BaudRate, "None", 8, "One")
$port.ReadTimeout = 500

try {
    $port.Open()
} catch {
    Write-Host "无法打开串口 $PortName : $_" -ForegroundColor Red
    Write-Host "提示：请确认 CH340G 已插入电脑且未被其他软件占用。" -ForegroundColor Yellow
    exit 1
}

try {
    while ($true) {
        Write-Host "`n==========================================================" -ForegroundColor Cyan
        Write-Host "  🏭 Modbus RTU 工业上位机测控台 ($PortName · $BaudRate bps)" -ForegroundColor Green
        Write-Host "==========================================================" -ForegroundColor Cyan
        Write-Host "  [1] 功能码 03H：读取全部 5 个保持寄存器（温湿度/告警/阈值）"
        Write-Host "  [2] 功能码 06H：远程修改【温度报警上限】"
        Write-Host "  [3] 功能码 06H：远程修改【湿度报警上限】"
        Write-Host "  [4] 连续轮询监控模式（每秒自动发一次 03H，按任意键停止）"
        Write-Host "  [0] 退出"
        $choice = Read-Host "`n请选择操作编号"

        if ($choice -eq "1") {
            # 01 03 00 00 00 05
            $rx = Send-ModbusFrame $port ([byte[]]@(0x01, 0x03, 0x00, 0x00, 0x00, 0x05))
            if ($rx -ne $null -and $rx.Length -ge 15 -and $rx[1] -eq 0x03) {
                $tRaw  = [int16](([int]$rx[3] -shl 8) -bor $rx[4])
                $hRaw  = [uint16](([int]$rx[5] -shl 8) -bor $rx[6])
                $alarm = ([int]$rx[7] -shl 8) -bor $rx[8]
                $tLim  = [int16](([int]$rx[9] -shl 8) -bor $rx[10])
                $hLim  = [uint16](([int]$rx[11] -shl 8) -bor $rx[12])
                $statusStr = if ($alarm -eq 1) { "🚨 告警中！" } else { "✅ 正常" }
                Write-Host ("  >>> 实时温度: {0:F1} ℃ | 实时湿度: {1:F1} %RH | 状态: {2}" -f ($tRaw/10.0), ($hRaw/10.0), $statusStr) -ForegroundColor Yellow
                Write-Host ("  >>> 当前阈值: 温度上限 {0:F1} ℃ | 湿度上限 {1:F1} %RH" -f ($tLim/10.0), ($hLim/10.0)) -ForegroundColor Gray
            }
        }
        elseif ($choice -eq "2") {
            $valStr = Read-Host "请输入新的温度报警上限（例如 25.0 立即触发报警，或 35.0 解除）"
            $valF = 0.0
            if ([double]::TryParse($valStr, [ref]$valF)) {
                $regVal = [int][math]::Round($valF * 10)
                $hi = [byte](($regVal -shr 8) -band 0xFF)
                $lo = [byte]($regVal -band 0xFF)
                $rx = Send-ModbusFrame $port ([byte[]]@(0x01, 0x06, 0x00, 0x03, $hi, $lo))
                if ($rx -ne $null -and $rx[1] -eq 0x06) {
                    Write-Host ("  ✅ 远程写入成功！温度报警上限已更新为 {0:F1} ℃" -f ($regVal/10.0)) -ForegroundColor Green
                }
            }
        }
        elseif ($choice -eq "3") {
            $valStr = Read-Host "请输入新的湿度报警上限（例如 40.0 或 65.0）"
            $valF = 0.0
            if ([double]::TryParse($valStr, [ref]$valF)) {
                $regVal = [int][math]::Round($valF * 10)
                $hi = [byte](($regVal -shr 8) -band 0xFF)
                $lo = [byte]($regVal -band 0xFF)
                $rx = Send-ModbusFrame $port ([byte[]]@(0x01, 0x06, 0x00, 0x04, $hi, $lo))
                if ($rx -ne $null -and $rx[1] -eq 0x06) {
                    Write-Host ("  ✅ 远程写入成功！湿度报警上限已更新为 {0:F1} %RH" -f ($regVal/10.0)) -ForegroundColor Green
                }
            }
        }
        elseif ($choice -eq "4") {
            Write-Host "开始连续轮询（按任意键返回主菜单）..." -ForegroundColor Yellow
            while (-not [Console]::KeyAvailable) {
                $rx = Send-ModbusFrame $port ([byte[]]@(0x01, 0x03, 0x00, 0x00, 0x00, 0x05))
                if ($rx -ne $null -and $rx.Length -ge 15 -and $rx[1] -eq 0x03) {
                    $tRaw  = [int16](([int]$rx[3] -shl 8) -bor $rx[4])
                    $hRaw  = [uint16](([int]$rx[5] -shl 8) -bor $rx[6])
                    $alarm = ([int]$rx[7] -shl 8) -bor $rx[8]
                    $statusStr = if ($alarm -eq 1) { "🚨 告警" } else { "✅ 正常" }
                    Write-Host ("  [{0}] 温度: {1:F1}℃ | 湿度: {2:F1}% | 状态: {3}" -f (Get-Date -Format "HH:mm:ss"), ($tRaw/10.0), ($hRaw/10.0), $statusStr) -ForegroundColor Yellow
                }
                Start-Sleep -Milliseconds 900
            }
            $null = [Console]::ReadKey($true)
        }
        elseif ($choice -eq "0") {
            break
        }
    }
} finally {
    if ($port.IsOpen) { $port.Close() }
}
