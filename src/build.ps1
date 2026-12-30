# build.ps1 —— 用本机 MinGW-w64 编译 飞卓桌面盒子
# 用法：powershell -ExecutionPolicy Bypass -File .\build.ps1
#
# 注意：MinGW 的 windres 不认中文路径（项目目录含「飞卓桌面盒子」），
# 所以先把源码同步到 %TEMP%\fzdeskbox_build（纯 ASCII）里编译，完成后把 exe 拷回 ..\app\。
$ErrorActionPreference = 'Stop'
$srcDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root   = Split-Path -Parent $srcDir
$appDir = Join-Path $root 'app'
$work   = Join-Path $env:TEMP 'fzdeskbox_build'

# 1) 找 g++.exe
$gpp = (Get-Command g++ -ErrorAction SilentlyContinue).Source
if (-not $gpp) {
    foreach ($c in @('C:\Dev\mingw64\bin\g++.exe', 'C:\mingw64\bin\g++.exe', "$env:ProgramFiles\mingw64\bin\g++.exe", (Join-Path $root 'tools\mingw64\bin\g++.exe'))) {
        if (Test-Path $c) { $gpp = $c; break }
    }
}
if (-not $gpp) {
    $hit = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Recurse -Filter 'g++.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($hit) { $gpp = $hit.FullName }
}
if (-not $gpp) { throw "未找到 g++.exe（winget install BrechtSanders.WinLibs.POSIX.UCRT）" }
Write-Host "编译器: $gpp"
$env:PATH = "$(Split-Path $gpp);$env:PATH"

# 2) 同步源码到 ASCII 工作目录
New-Item -ItemType Directory -Force -Path $work, $appDir | Out-Null
Get-ChildItem $srcDir -File | Where-Object { $_.Extension -in @('.cpp', '.h', '.rc', '.ico') } |
    ForEach-Object { Copy-Item $_.FullName (Join-Path $work $_.Name) -Force }
Set-Location $work

# 3) 资源：图标 + 版本信息
$res = @()
if (Test-Path 'app.rc') {
    $windres = Join-Path (Split-Path $gpp) 'windres.exe'
    if (Test-Path $windres) {
        & $windres --codepage=65001 -O coff -o 'app_res.o' 'app.rc'
        if ($LASTEXITCODE -ne 0) { throw "windres 失败 exit=$LASTEXITCODE" }
        $res += 'app_res.o'
        Write-Host '资源已编译：图标 + 版本信息'
    }
}

# 4) 编译
$src = @('main.cpp', 'app.cpp', 'config.cpp', 'desktop_icons.cpp', 'icons.cpp', 'overlay.cpp', 'interaction.cpp', 'updater.cpp')
$cargs = @(
    '-std=c++17', '-municode', '-mwindows', '-O2', '-s',
    '-DUNICODE', '-D_UNICODE', '-Wall', '-Wno-unused-parameter', '-Wno-missing-field-initializers'
) + $src + $res + @(
    '-o', 'FeiZhuoDeskBox.exe',
    '-lgdiplus', '-luser32', '-lgdi32', '-lshell32', '-lole32', '-lwinhttp',
    '-lshlwapi', '-lcomctl32', '-lmsimg32', '-luuid', '-lcomdlg32',
    '-static', '-static-libgcc', '-static-libstdc++'
)
& $gpp @cargs
if ($LASTEXITCODE -ne 0) { throw "编译失败 exit=$LASTEXITCODE" }

# 5) 拷回 app\
$exeOut = Join-Path $appDir 'FeiZhuoDeskBox.exe'
Copy-Item (Join-Path $work 'FeiZhuoDeskBox.exe') $exeOut -Force
Write-Host ("编译成功: {0}  ({1:N0} 字节)" -f $exeOut, (Get-Item $exeOut).Length)
