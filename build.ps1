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
Write-Host ("已生成 dist\PeripheralBattery.exe（{0:N0} 字节）" -f $file.Length)
