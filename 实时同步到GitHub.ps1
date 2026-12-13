# -*- coding: utf-8 -*-
<#
.SYNOPSIS
    STM32H743 工程目录实时监听与 GitHub 自动同步脚本
.DESCRIPTION
    实时监听 F:\Embedded_Workspace\03_H743_Cabinet_Monitor 下源码(.c/.h/.ioc)、笔记(.md/.docx)等文件的保存变更，
    防抖 8 秒后自动执行 git add / commit / push，确保代码与学习成果实时同步到 GitHub 远程仓库。
#>

$RepoPath = "F:\Embedded_Workspace\03_H743_Cabinet_Monitor"
$DebounceSeconds = 8

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
Set-Location -Path $RepoPath

function Write-Log($Msg, $Color = "White") {
    $ts = Get-Date -Format "HH:mm:ss"
    Write-Host "[$ts] $Msg" -ForegroundColor $Color
}

function Invoke-GitSync {
    Set-Location -Path $RepoPath
    $status = git status --porcelain
    if ([string]::IsNullOrWhiteSpace($status)) {
        return
    }

    $changedList = ($status -split "`n" | ForEach-Object { $_.Trim() }) -join "; "
    $shortFiles = ($status -split "`n" | ForEach-Object {
        $parts = $_.Trim() -split "\s+", 2
        if ($parts.Count -eq 2) { Split-Path $parts[1] -Leaf }
    } | Select-Object -Unique -First 4) -join ", "

    $timeTag = Get-Date -Format "yyyy-MM-dd HH:mm:ss"
    $commitMsg = "sync($timeTag): update $shortFiles"

    Write-Log "检测到工程变更: $changedList" "Cyan"
    git add .
    git commit -m $commitMsg | Out-Null
    if ($LASTEXITCODE -eq 0) {
        Write-Log "正在推送到 GitHub (origin/main)..." "Yellow"
        git push origin main
        if ($LASTEXITCODE -eq 0) {
            Write-Log "✅ 实时同步成功！($commitMsg)" "Green"
        } else {
            Write-Log "❌ 推送失败，请检查网络或代理状态，将在下次变更时自动重试。" "Red"
        }
    }
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  🚀 STM32H743 工程实时同步守护已启动" -ForegroundColor Green
Write-Host "  📂 监听目录: $RepoPath" -ForegroundColor Gray
Write-Host "  🌐 目标仓库: https://github.com/jjz-zzj/stm32h743-cabinet-monitor" -ForegroundColor Gray
Write-Host "  ⏱️ 防抖间隔: $DebounceSeconds 秒（保存文件后自动同步，按 Ctrl+C 停止）" -ForegroundColor Yellow
Write-Host "==========================================================" -ForegroundColor Cyan

# 启动时先检查一次是否有未提交变更
Invoke-GitSync

$watcher = New-Object System.IO.FileSystemWatcher
$watcher.Path = $RepoPath
$watcher.IncludeSubdirectories = $true
$watcher.EnableRaisingEvents = $true

$ignorePattern = "\\(\.git|Objects|Listings|DebugConfig|RTE)\\|\.(uvoptx|uvguix|axf|hex|bin|o|d|crf|dep|lnp|htm|sct|map|iex|tmp|log|bak)$|build_log\.htm$"

$lastEventTime = [DateTime]::MinValue
$pendingSync = $false

$onChange = {
    $path = $Event.SourceEventArgs.FullPath
    if ($path -match $ignorePattern) { return }
    $script:lastEventTime = Get-Date
    $script:pendingSync = $true
}

$handlers = @(
    Register-ObjectEvent $watcher "Changed" -Action $onChange
    Register-ObjectEvent $watcher "Created" -Action $onChange
    Register-ObjectEvent $watcher "Deleted" -Action $onChange
    Register-ObjectEvent $watcher "Renamed" -Action $onChange
)

try {
    while ($true) {
        Start-Sleep -Milliseconds 1000
        if ($script:pendingSync) {
            $elapsed = ((Get-Date) - $script:lastEventTime).TotalSeconds
            if ($elapsed -ge $DebounceSeconds) {
                $script:pendingSync = $false
                Invoke-GitSync
            }
        }
    }
} finally {
    $handlers | ForEach-Object { Unregister-Event -SubscriptionId $_.Id -ErrorAction SilentlyContinue }
    $watcher.Dispose()
    Write-Log "实时同步监听器已安全退出。" "Yellow"
}
