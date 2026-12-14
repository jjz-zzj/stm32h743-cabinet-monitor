# STM32H743 工业机柜监护系统 - Modbus-TCP 以太网上位机测控台 (免依赖)
param(
    [string]$HostIP = '192.168.10.100',
    [int]$Port = 502
)

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$Host.UI.RawUI.WindowTitle = 'STM32H743 Modbus-TCP Console'

function Bytes-ToHex([byte[]]$b) {
    return ($b | ForEach-Object { $_.ToString('X2') }) -join ' '
}

function Send-ModbusTCP([byte[]]$frame) {
    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $ar = $client.BeginConnect($HostIP, $Port, $null, $null)
        if (-not $ar.AsyncWaitHandle.WaitOne(1500, $false)) {
            throw '连接超时，请检查网线与电脑有线网卡 IP (192.168.10.1)'
        }
        $client.EndConnect($ar)
        $stream = $client.GetStream()
        $stream.ReadTimeout = 1500
        $stream.Write($frame, 0, $frame.Length)
        Write-Host ('  TX -> ' + (Bytes-ToHex $frame)) -ForegroundColor Cyan

        $buf = New-Object byte[] 64
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -le 0) { throw '未收到从机回复' }
        $rx = $buf[0..($n - 1)]
        Write-Host ('  RX <- ' + (Bytes-ToHex $rx)) -ForegroundColor Green
        return $rx
    } finally {
        $client.Close()
    }
}

$transId = 1

Write-Host '============================================================' -ForegroundColor Yellow
Write-Host '  STM32H743 工业机柜监控 - Modbus-TCP 以太网上位机 (W5500)' -ForegroundColor Yellow
Write-Host ("  目标地址: {0}:{1}  |  Web页: http://{0}" -f $HostIP, $Port) -ForegroundColor Gray
Write-Host '============================================================' -ForegroundColor Yellow
Write-Host '指令说明:'
Write-Host '  r             -> 发送 03H 读取实时温湿度/告警/阈值 (5个寄存器)'
Write-Host '  w 3 250       -> 发送 06H 把温度上限改为 25.0℃ (触发大屏+蜂鸣器告警)'
Write-Host '  w 3 320       -> 发送 06H 把温度上限恢复 32.0℃'
Write-Host '  w 4 500       -> 发送 06H 把湿度上限改为 50.0%'
Write-Host '  loop          -> 每秒自动轮询实时数据 (按 Ctrl+C 停止)'
Write-Host '  q             -> 退出'
Write-Host ''

function Do-Read {
    $script:transId = ($script:transId + 1) -band 0xFFFF
    [byte[]]$req = @(
        [byte]($script:transId -shr 8), [byte]($script:transId -band 0xFF),
        0x00, 0x00, 0x00, 0x06,
        0x01, 0x03, 0x00, 0x00, 0x00, 0x05
    )
    $rx = Send-ModbusTCP $req
    if ($rx.Length -ge 19 -and $rx[7] -eq 0x03) {
        $rawT = ([int]$rx[9] -shl 8) -bor $rx[10]
        if ($rawT -ge 32768) { $rawT -= 65536 }
        $t    = $rawT / 10.0
        $h    = (([int]$rx[11] -shl 8) -bor $rx[12]) / 10.0
        $al   = ([int]$rx[13] -shl 8) -bor $rx[14]
        $tLim = (([int]$rx[15] -shl 8) -bor $rx[16]) / 10.0
        $hLim = (([int]$rx[17] -shl 8) -bor $rx[18]) / 10.0
        $st = if ($al -ne 0) { 'ALARM 告警中!' } else { 'NORMAL 正常' }
        $col = if ($al -ne 0) { 'Red' } else { 'Green' }
        Write-Host ('  [解析] 温度: {0:F1}℃ | 湿度: {1:F1}% | 状态: {2} | 上限: T>{3:F1}℃, H>{4:F1}%' -f $t, $h, $st, $tLim, $hLim) -ForegroundColor $col
    }
}

while ($true) {
    $cmd = Read-Host 'Modbus-TCP>'
    if ([string]::IsNullOrWhiteSpace($cmd)) { continue }
    $parts = $cmd.Trim().Split(' ', [System.StringSplitOptions]::RemoveEmptyEntries)
    try {
        switch ($parts[0].ToLower()) {
            'q' { return }
            'r' { Do-Read }
            'loop' {
                Write-Host '开始持续轮询 (按 Ctrl+C 退出)...' -ForegroundColor Yellow
                while ($true) { Do-Read; Start-Sleep -Seconds 1 }
            }
            'w' {
                if ($parts.Length -lt 3) { Write-Host '用法: w <寄存器3或4> <数值x10> 例如 w 3 250' -ForegroundColor Red; break }
                $addr = [int]$parts[1]
                $val  = [int]$parts[2]
                $script:transId = ($script:transId + 1) -band 0xFFFF
                [byte[]]$req = @(
                    [byte]($script:transId -shr 8), [byte]($script:transId -band 0xFF),
                    0x00, 0x00, 0x00, 0x06,
                    0x01, 0x06,
                    [byte]($addr -shr 8), [byte]($addr -band 0xFF),
                    [byte]($val  -shr 8), [byte]($val  -band 0xFF)
                )
                $null = Send-ModbusTCP $req
                Write-Host ('  [成功] 远程改写寄存器[{0}] = {1} ({2:F1})' -f $addr, $val, ($val / 10.0)) -ForegroundColor Yellow
            }
            default { Write-Host '未知指令，请输入 r / w 3 250 / loop / q' -ForegroundColor Red }
        }
    } catch {
        Write-Host ('  [错误] ' + $_.Exception.Message) -ForegroundColor Red
    }
}
