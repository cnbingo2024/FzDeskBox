<#
.SYNOPSIS
    发布后补一步：给「在线更新」准备单文件 exe，并把 version.json 的 url 指到它。

.DESCRIPTION
    build-release.ps1 生成的 version.json 里 url 指向绿色 zip；
    但程序内的更新器只接受 PE 单文件（会校验 MZ 头），拿 zip 会报
    「下载到的不是可执行文件（缺少 MZ 头）」。本脚本：
      1) 把 app\FeiZhuoDeskBox.exe 复制成 site\download\FzDeskBox-<版本>.exe
      2) 把 version.json 的 url 改成这个 exe，另存 zip / setup 两个字段留档
      3) 打印还需要手工上传的文件

.EXAMPLE
    .\post-release.ps1 -Version 23.2.0
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Version,
    [string]$ProjectRoot = (Split-Path -Parent $PSScriptRoot),
    [string]$Slug = 'fzdeskbox',
    [string]$PublicBase = 'https://tools.80pm.com'
)

$ErrorActionPreference = 'Stop'

$appExe  = Join-Path $ProjectRoot 'app\FeiZhuoDeskBox.exe'
$dlDir   = Join-Path $ProjectRoot 'site\download'
$verJson = Join-Path $ProjectRoot 'site\version.json'
foreach ($f in @($appExe, $verJson)) { if (-not (Test-Path $f)) { throw "找不到 $f" } }

$exeName = "FzDeskBox-$Version.exe"
$zipName = "FzDeskBox-$Version.zip"
$setName = "FzDeskBox-$Version-Setup.exe"

Copy-Item $appExe (Join-Path $dlDir $exeName) -Force

$j = Get-Content $verJson -Raw -Encoding UTF8 | ConvertFrom-Json
$j.url = "$PublicBase/$Slug/download/$exeName"
$j | Add-Member -NotePropertyName zip   -NotePropertyValue "$PublicBase/$Slug/download/$zipName"   -Force
$j | Add-Member -NotePropertyName setup -NotePropertyValue "$PublicBase/$Slug/download/$setName" -Force
$j | ConvertTo-Json | Set-Content $verJson -Encoding UTF8

$h = (Get-FileHash (Join-Path $dlDir $exeName) -Algorithm MD5).Hash.ToLower()
Write-Host "* 更新器目标: $($j.url)"
Write-Host "* exe MD5: $h"
Write-Host "* 还要手工上传（scp 到服务器 uploads/packages/ 后 ln -f 到 $Slug/download/）："
Write-Host "    $exeName"
Write-Host "    $setName"
