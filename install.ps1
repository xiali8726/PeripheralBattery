# 安装 PeripheralBattery 到 %LOCALAPPDATA%，并启动
$ErrorActionPreference = 'Stop'

$source = @(
    (Join-Path $PSScriptRoot 'dist\PeripheralBattery.exe'),
    (Join-Path $PSScriptRoot 'build\PeripheralBattery.exe')
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if (-not $source) {
    throw '找不到 PeripheralBattery.exe，请先运行 build.ps1'
}

$targetDir = Join-Path $env:LOCALAPPDATA 'PeripheralBattery'
$targetExe = Join-Path $targetDir 'PeripheralBattery.exe'

New-Item -ItemType Directory -Force $targetDir | Out-Null

Get-Process PeripheralBattery -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 300

Copy-Item $source $targetExe -Force
Start-Process -FilePath $targetExe

Write-Host "已安装并启动：$targetExe"
Write-Host '托盘图标若在“隐藏的图标”中，请拖到任务栏；右键菜单可开关开机自启。'
