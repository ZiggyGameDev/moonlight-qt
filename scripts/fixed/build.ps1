# moonlight-fixed: build Moonlight for Windows x64 and (with -Publish) release it, so every
# installed copy updates itself (app/backend/updater.h).
#
#   powershell -ExecutionPolicy Bypass -File scripts\fixed\build.ps1                 # build only
#   powershell -ExecutionPolicy Bypass -File scripts\fixed\build.ps1 -Publish -Notes "what changed"
#
# Output: dist\moonlight-fixed-windows-x64.zip and dist\latest.json. Publishing makes GitHub
# release fixed-<build> on ZiggyGameDev/moonlight-qt with both, plus install.ps1. Installed
# copies read releases/latest/download/latest.json, so the newest release is what they get.
#
# Needs: Visual Studio 2022 with MSVC 14.35+ (VCVARS_VER picks the toolset, default 14.44),
# Qt 6 MSVC (QT_BIN, default C:\Qt\6.12.1\msvc2022_64\bin), 7-Zip, and gh logged in.
param(
    [switch]$Publish,
    [string]$Notes = "",
    [string]$Repo = "ZiggyGameDev/moonlight-qt"
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
Set-Location $root

$build = Get-Date -Format 'yyyyMMddHHmm'
$version = (Get-Content app\version.txt -Raw).Trim()
$qtBin = if ($env:QT_BIN) { $env:QT_BIN } else { 'C:\Qt\6.12.1\msvc2022_64\bin' }
$vcVer = if ($env:VCVARS_VER) { $env:VCVARS_VER } else { '14.44' }
$sevenZip = 'C:\Program Files\7-Zip'

if (-not (Test-Path libs\windows\lib\x64)) { & .\setup-deps.ps1 }

Write-Host "Building moonlight-fixed $version build $build" -ForegroundColor Cyan
$env:FIXED_BUILD = $build
# build-arch.bat takes the last qmake on PATH for QT_PATH: keep other Qts (Anaconda...) off it
$env:PATH = (($env:PATH -split ';') | Where-Object { $_ -and -not (Test-Path (Join-Path $_ 'qmake.exe')) }) -join ';'
$env:VCVARS_VER = $vcVer
cmd /c "set PATH=$qtBin;$sevenZip;%PATH%&& scripts\build-arch.bat Release x64"
if ($LASTEXITCODE -ne 0) { throw "build-arch.bat failed ($LASTEXITCODE)" }

$deploy = Join-Path $root 'build\deploy-x64-release'
if (-not (Test-Path "$deploy\Moonlight.exe")) { throw "No Moonlight.exe in $deploy" }

$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null
$zip = Join-Path $dist 'moonlight-fixed-windows-x64.zip'
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path "$deploy\*" -DestinationPath $zip -CompressionLevel Optimal

$tag = "fixed-$build"
$url = "https://github.com/$Repo/releases/download/$tag/moonlight-fixed-windows-x64.zip"
$manifest = [ordered]@{
    build     = [int64]$build
    version   = $version
    notes     = $Notes
    published = (Get-Date).ToUniversalTime().ToString('o')
    windows   = [ordered]@{
        x64 = [ordered]@{
            url    = $url
            sha256 = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
            size   = (Get-Item $zip).Length
        }
    }
}
# No BOM: Qt's JSON parser rejects one, and Windows PowerShell's -Encoding utf8 adds it
[IO.File]::WriteAllText((Join-Path $dist 'latest.json'), ($manifest | ConvertTo-Json -Depth 5))
Copy-Item (Join-Path $PSScriptRoot 'install.ps1') $dist -Force
Write-Host "Built $zip" -ForegroundColor Green

if ($Publish) {
    $title = "moonlight-fixed $version build $build"
    $body = if ($Notes) { $Notes } else { $title }
    gh release create $tag -R $Repo --target (git rev-parse HEAD) --title $title --notes $body `
        $zip (Join-Path $dist 'latest.json') (Join-Path $dist 'install.ps1')
    if ($LASTEXITCODE -ne 0) { throw "gh release create failed" }
    Write-Host "Published $tag" -ForegroundColor Green
}
