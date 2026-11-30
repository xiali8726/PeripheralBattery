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

# 工作区目录若带 Low 完整性标签（某些 DSH 工作区会继承），编译出来的 exe 也会
# 带上它。Low 进程里 WinRT 的 RoGetActivationFactory 会被 UIPI 拦住，
# Windows.Gaming.Input 就读不到手柄（表现为"手柄电量未知"）。复制到普通目录
# 后重新确认一次，必要时显式提升到 Medium。
$label = (icacls $targetExe 2>&1 | Select-String 'Mandatory Label' | ForEach-Object { $_.Line }) -join ''
if ($label -match 'Low Mandatory Level') {
    & icacls $targetExe /setintegritylevel Medium | Out-Null
    Write-Host '已将程序完整性级别提升到 Medium（否则 WinRT 读不到手柄电量）。'
}

Start-Process -FilePath $targetExe

Write-Host "已安装并启动：$targetExe"
Write-Host '托盘图标若在“隐藏的图标”中，请拖到任务栏；右键菜单可开关开机自启。'
