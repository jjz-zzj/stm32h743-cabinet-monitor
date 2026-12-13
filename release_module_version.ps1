# -*- coding: utf-8 -*-
<#
.SYNOPSIS
    新模块阶段版本一键发布助手（更新 CHANGELOG + 提交代码 + 打 Git Tag + 推送 GitHub）
#>

$RepoPath = "F:\Embedded_Workspace\03_H743_Cabinet_Monitor"
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
Set-Location -Path $RepoPath

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host "  🏷️  STM32H743 新模块版本发布助手 (Git Tag + Sync)" -ForegroundColor Green
Write-Host "==========================================================" -ForegroundColor Cyan

# 显示已有版本标签
$existingTags = git tag --sort=-creatordate
if ($existingTags) {
    Write-Host "`n当前已有历史版本：" -ForegroundColor Yellow
    $existingTags | Select-Object -First 5 | ForEach-Object { Write-Host "  • $_" -ForegroundColor Gray }
}

Write-Host "`n请按提示输入本次接入的新模块版本信息：" -ForegroundColor White
$ver = Read-Host "1. 版本号 (例如 v3.0-stage3-buzzer-relay)"
if ([string]::IsNullOrWhiteSpace($ver)) {
    Write-Host "版本号不能为空，已取消。" -ForegroundColor Red
    exit 1
}

$title = Read-Host "2. 本版本核心新增内容 (例如 接入5V蜂鸣器与继电器，实现高温自动告警)"
if ([string]::IsNullOrWhiteSpace($title)) {
    $title = "完成新模块接入与验证"
}

$detail = Read-Host "3. 接线引脚或实测备注 (可选，直接回车跳过)"

$dateStr = Get-Date -Format "yyyy-MM-dd HH:mm"

# 更新 CHANGELOG.md（在第一个 --- 分割线后插入新版本日志）
$changelogPath = Join-Path $RepoPath "CHANGELOG.md"
if (Test-Path $changelogPath) {
    $content = Get-Content $changelogPath -Encoding UTF8 -Raw
    $newEntry = "`r`n## [$ver] - $dateStr · $title ✅`r`n- **核心更新**：$title`r`n"
    if (-not [string]::IsNullOrWhiteSpace($detail)) {
        $newEntry += "- **接线与实测**：$detail`r`n"
    }
    $newEntry += "`r`n---"

    $idx = $content.IndexOf("---")
    if ($idx -ne -1) {
        $updated = $content.Substring(0, $idx + 3) + "`r`n" + $newEntry + $content.Substring($idx + 3)
        [System.IO.File]::WriteAllText($changelogPath, $updated, [System.Text.UTF8Encoding]::new($false))
        Write-Host "✅ 已自动更新 CHANGELOG.md" -ForegroundColor Green
    }
}

git add .
git commit -m "release($ver): $title"
if ($LASTEXITCODE -ne 0) {
    Write-Host "ℹ️ 没有检测到额外代码文件变更，直接基于当前最新状态打版本标签。" -ForegroundColor Yellow
}

$tagMsg = "$title"
if (-not [string]::IsNullOrWhiteSpace($detail)) { $tagMsg += " | $detail" }
git tag -a $ver -m $tagMsg

if ($LASTEXITCODE -eq 0) {
    Write-Host "✅ 已创建本地版本标签: $ver" -ForegroundColor Green
    Write-Host "正在同步代码与版本标签到 GitHub..." -ForegroundColor Cyan
    git push origin main --tags
    if ($LASTEXITCODE -eq 0) {
        Write-Host "`n🎉 恭喜！新版本 [$ver] 已成功发布并实时同步到 GitHub！" -ForegroundColor Green
    } else {
        Write-Host "`n⚠️ 推送失败，请检查网络连接或远程仓库配置。" -ForegroundColor Red
    }
} else {
    Write-Host "❌ 创建标签失败（可能该版本号已存在）。" -ForegroundColor Red
}
