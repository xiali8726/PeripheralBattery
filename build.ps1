# 编译 PeripheralBattery（MinGW-w64 g++，静态链接）
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$compiler = (Get-Command g++ -ErrorAction Stop).Source
$cCompiler = (Get-Command gcc -ErrorAction Stop).Source

New-Item -ItemType Directory -Force (Join-Path $root 'build') | Out-Null
New-Item -ItemType Directory -Force (Join-Path $root 'dist') | Out-Null

# WinRT（Windows.Gaming.Input）部分必须按 C 编译：MinGW 的 WinRT 头在 C++ 模式下
# 有 IReference<boolean> / IReference<BYTE> 的重复定义问题。
$wgiObject = Join-Path $root 'build\wgi.o'
& $cCompiler -std=c11 -O2 -DUNICODE -D_UNICODE -c (Join-Path $root 'src\wgi.c') -o $wgiObject
if ($LASTEXITCODE -ne 0) {
    throw "编译 wgi.c 失败（gcc 退出码 $LASTEXITCODE）"
}

$sources = @(
    'src\hid.cpp',
    'src\providers.cpp',
    'src\service.cpp',
    'src\icon.cpp',
    'src\main.cpp'
) | ForEach-Object { Join-Path $root $_ }

$arguments = @(
    '-std=c++17', '-O2', '-s', '-municode', '-mwindows',
    '-DUNICODE', '-D_UNICODE',
    '-o', (Join-Path $root 'build\PeripheralBattery.exe')
) + $sources + @(
    $wgiObject,
    '-lsetupapi', '-lhid', '-lcomctl32', '-lgdi32', '-luser32',
    '-lshell32', '-ladvapi32',
    '-static', '-static-libgcc', '-static-libstdc++'
)

& $compiler @arguments
if ($LASTEXITCODE -ne 0) {
    throw "编译失败（g++ 退出码 $LASTEXITCODE）"
}

Copy-Item (Join-Path $root 'build\PeripheralBattery.exe') (Join-Path $root 'dist\PeripheralBattery.exe') -Force
$file = Get-Item (Join-Path $root 'dist\PeripheralBattery.exe')

# 工作区目录可能带 Low 完整性标签（DSH 工作区常见），编译产物会继承它。
# Low 进程里 WinRT 的 RoGetActivationFactory 会被 UIPI 拒绝，
# Windows.Gaming.Input 就读不到 Xbox 手柄 —— 表现为"手柄电量未知"。
# 注意：**无法就地提升**（目录是 Low，子文件被继承规则锁住，icacls 会 Access denied），
# 但**复制到普通目录后标签不会跟着走**，所以 install.ps1 装到 %LOCALAPPDATA% 后
# 就是 Medium、可以正常读手柄。这里只做提示，避免踩坑。
$label = (icacls $file.FullName 2>&1 | Select-String 'Mandatory Label' | ForEach-Object { $_.Line }) -join ''
if ($label -match 'Low Mandatory Level') {
    Write-Host ''
    Write-Host '注意：当前工作区目录带 Low 完整性标签，dist 里的 exe 直接运行会读不到'
    Write-Host '      手柄电量（WinRT/Windows.Gaming.Input 被 UIPI 拦住）。'
    Write-Host '      请用 install.ps1 安装到 %LOCALAPPDATA% 后再运行 —— 复制出来的文件'
    Write-Host '      不带 Low 标签，功能正常。'
    Write-Host ''
}

Write-Host ("已生成 dist\PeripheralBattery.exe（{0:N0} 字节）" -f $file.Length)
