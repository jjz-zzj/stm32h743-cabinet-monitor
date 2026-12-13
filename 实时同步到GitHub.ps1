# -*- coding: utf-8 -*-
<#
.SYNOPSIS
    STM32H743 工程目录实时监听与 GitHub 自动同步脚本
.DESCRIPTION
    使用 PowerShell 原生事件队列监听 F:\Embedded_Workspace\03_H743_Cabinet_Monitor 的源码与笔记变更，
    防抖 6 秒后自动执行 git add / commit / push，同步代码与版本至 GitHub 远程仓库。
#>

$RepoPath = "F:\Embedded_Workspace\03_H743_Cabinet_Monitor"
$DebounceSeconds = 6

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
Set-Location -Path $RepoPath

function Write-Log($Msg, $Color = "White") {
    $ts = Get-Date -Format "HH:mm:ss"
    Write-Host "[$ts] $Msg" -ForegroundColor $Color
}

function Invoke-GitSync {
    Set-Location -Path $RepoPath
    $status = git -c core.quotepath=false status --porcelain
    if ([string]::IsNullOrWhiteSpace($status)) {
        return
    }

    $lines = $status -split "`r?`n" | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    $shortFiles = ($lines | ForEach-Object {
        $trimLine = $_.Trim()
        if ($trimLine.Length -gt 2) {
            $rel = $trimLine.Substring(2).Trim().Trim('"')
            Split-Path $rel -Leaf
        }
    } | Select-Object -Unique -First 3) -join ", "

    $timeTag = Get-Date -Format "yyyy-MM-dd HH:mm:ss"
    $commitMsg = "sync($timeTag): update $shortFiles"

    Write-Log "检测到文件变更 ($($lines.Count) 项): $shortFiles" "Cyan"
    git add .
    git commit -m $commitMsg | Out-Null
    if ($LASTEXITCODE -eq 0) {
        Write-Log "正在实时推送到 GitHub (origin/main)..." "Yellow"
        git push origin main --tags
        if ($LASTEXITCODE -eq 0) {
            Write-Log "✅ 实时同步成功！($commitMsg)" "Green"
        } else {
            Write-Log "❌ 推送失败，将在下次变更时自动重试。" "Red"
        }
    }
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  🚀 STM32H743 工程实时同步守护已启动" -ForegroundColor Green
Write-Host "  📂 监听目录: $RepoPath" -ForegroundColor Gray
Write-Host "  🌐 目标仓库: https://github.com/jjz-zzj/stm32h743-cabinet-monitor" -ForegroundColor Gray
Write-Host "  ⏱️ 防抖间隔: $DebounceSeconds 秒（保存文件后自动同步，按 Ctrl+C 停止）" -ForegroundColor Yellow
Write-Host "==========================================================" -ForegroundColor Cyan

# 启动时先检查一次积压变更
Invoke-GitSync

$watcher = New-Object System.IO.FileSystemWatcher
$watcher.Path = $RepoPath
$watcher.IncludeSubdirectories = $true
$watcher.NotifyFilter = [System.IO.NotifyFilters]::FileName -bor [System.IO.NotifyFilters]::LastWrite -bor [System.IO.NotifyFilters]::DirectoryName
$watcher.EnableRaisingEvents = $true

# 清理可能残留的事件订阅
Get-EventSubscriber | Where-Object { $_.SourceIdentifier -like "H743FS_*" } | Unregister-Event
Get-Event | Where-Object { $_.SourceIdentifier -like "H743FS_*" } | Remove-Event

$null = Register-ObjectEvent $watcher "Changed" -SourceIdentifier "H743FS_Changed"
$null = Register-ObjectEvent $watcher "Created" -SourceIdentifier "H743FS_Created"
$null = Register-ObjectEvent $watcher "Deleted" -SourceIdentifier "H743FS_Deleted"
$null = Register-ObjectEvent $watcher "Renamed" -SourceIdentifier "H743FS_Renamed"

$ignorePattern = "\\(\.git|Objects|Listings|DebugConfig|RTE)\\|\.(uvoptx|uvguix|axf|hex|bin|o|d|crf|dep|lnp|htm|sct|map|iex|tmp|log|bak)$|build_log\.htm$"

$lastEventTime = [DateTime]::MinValue
$pendingSync = $false

try {
    while ($true) {
        $ev = Wait-Event -Timeout 1
        if ($ev -ne $null) {
            $allEvents = Get-Event | Where-Object { $_.SourceIdentifier -like "H743FS_*" }
            foreach ($e in $allEvents) {
                $fullPath = $e.SourceEventArgs.FullPath
                Remove-Event -EventIdentifier $e.EventIdentifier -ErrorAction SilentlyContinue
                if ($fullPath -and ($fullPath -notmatch $ignorePattern)) {
                    $lastEventTime = Get-Date
                    $pendingSync = $true
                }
            }
        }
        if ($pendingSync) {
            $elapsed = ((Get-Date) - $lastEventTime).TotalSeconds
            if ($elapsed -ge $DebounceSeconds) {
                $pendingSync = $false
                Invoke-GitSync
            }
        }
    }
} finally {
    Get-EventSubscriber | Where-Object { $_.SourceIdentifier -like "H743FS_*" } | Unregister-Event
    $watcher.Dispose()
    Write-Log "实时同步监听器已安全退出。" "Yellow"
}
