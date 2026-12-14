# STM32H743 W5500 有线直连一键配网 + 端到端测试脚本
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host '正在请求管理员权限以配置有线网卡静态 IP (不影响 Wi-Fi 上网)...' -ForegroundColor Yellow
    Start-Process powershell -Verb RunAs -ArgumentList "-ExecutionPolicy Bypass -File `"$PSCommandPath`""
    exit
}

$alias = '以太网'
Write-Host '=========================================================' -ForegroundColor Cyan
Write-Host '  STM32H743 + W5500 有线直连一键配网与全链路测试' -ForegroundColor Cyan
Write-Host '=========================================================' -ForegroundColor Cyan

Write-Host "[1/3] 正在将有线网卡 [$alias] 设为 192.168.10.1 / 255.255.255.0 (不设网关，不影响Wi-Fi)..."
& netsh interface ipv4 set address name="$alias" static 192.168.10.1 255.255.255.0 | Out-Null
Start-Sleep -Seconds 2

$ipNow = (Get-NetIPAddress -InterfaceAlias $alias -AddressFamily IPv4 -ErrorAction SilentlyContinue | Select-Object -First 1).IPAddress
Write-Host "      当前有线网卡 IP: $ipNow" -ForegroundColor Green

Write-Host "`n[2/3] 正在 Ping STM32H743 (W5500: 192.168.10.100)..." -ForegroundColor Yellow
& ping -n 4 192.168.10.100

Write-Host "`n[3/3] 正在测试 Modbus-TCP (192.168.10.100:502) 读取实时传感器数据..." -ForegroundColor Yellow
try {
    $client = New-Object System.Net.Sockets.TcpClient
    $ar = $client.BeginConnect('192.168.10.100', 502, $null, $null)
    if ($ar.AsyncWaitHandle.WaitOne(2000, $false)) {
        $client.EndConnect($ar)
        $stream = $client.GetStream()
        $stream.ReadTimeout = 2000
        [byte[]]$req = @(0x00,0x01, 0x00,0x00, 0x00,0x06, 0x01,0x03, 0x00,0x00, 0x00,0x05)
        $stream.Write($req, 0, $req.Length)
        $buf = New-Object byte[] 64
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -ge 19) {
            $hex = ($buf[0..($n-1)] | ForEach-Object { $_.ToString('X2') }) -join ' '
            $t = ((([int]$buf[9] -shl 8) -bor $buf[10]) / 10.0)
            $h = ((([int]$buf[11] -shl 8) -bor $buf[12]) / 10.0)
            $al = ([int]$buf[13] -shl 8) -bor $buf[14]
            $tl = ((([int]$buf[15] -shl 8) -bor $buf[16]) / 10.0)
            $hl = ((([int]$buf[17] -shl 8) -bor $buf[18]) / 10.0)
            Write-Host "  RX <- $hex" -ForegroundColor Green
            Write-Host ("  [实测成功!] 温度: {0:F1}℃ | 湿度: {1:F1}% | 告警: {2} | 上限: T>{3:F1}℃, H>{4:F1}%" -f $t, $h, $al, $tl, $hl) -ForegroundColor Green
        }
        $client.Close()
    } else {
        Write-Host '  [提示] TCP 502 连接超时：请先确认 Keil 已按 F8 下载程序并按了 SW2 复位键，且串口显示 Ver=0x04。' -ForegroundColor Red
    }
} catch {
    Write-Host ('  [错误] ' + $_.Exception.Message) -ForegroundColor Red
}

Write-Host "`n测试完成！你可以直接在浏览器打开: http://192.168.10.100" -ForegroundColor Cyan
Read-Host '按回车键关闭窗口'
