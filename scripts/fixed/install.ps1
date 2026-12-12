# moonlight-fixed: install (or reinstall) the newest build for this user. No admin needed.
#
#   irm https://github.com/ZiggyGameDev/moonlight-qt/releases/latest/download/install.ps1 | iex
#
# Installs to %LOCALAPPDATA%\Programs\MoonlightFixed and adds Start menu and desktop
# shortcuts. After this the app updates itself. Settings and pairing are shared with regular
# Moonlight (same registry key), so the paired PCs are already there.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$repo = 'ZiggyGameDev/moonlight-qt'
$dest = Join-Path $env:LOCALAPPDATA 'Programs\MoonlightFixed'

$manifest = Invoke-RestMethod "https://github.com/$repo/releases/latest/download/latest.json"
$asset = $manifest.windows.x64
Write-Host "Installing moonlight-fixed $($manifest.version) build $($manifest.build)"

$tmp = Join-Path $env:TEMP 'moonlight-fixed-install'
New-Item -ItemType Directory -Force $tmp | Out-Null
$zip = Join-Path $tmp 'moonlight-fixed.zip'
Invoke-WebRequest $asset.url -OutFile $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
if ($hash -ne $asset.sha256) { throw "Download is corrupt (sha256 $hash, expected $($asset.sha256))" }

Get-Process Moonlight -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$dest*" } | Stop-Process -Force
New-Item -ItemType Directory -Force $dest | Out-Null
# Not Expand-Archive: a PowerShell 7 module path inherited from the parent breaks it
Add-Type -AssemblyName System.IO.Compression.FileSystem
$unz = Join-Path $tmp 'unzipped'
if (Test-Path $unz) { Remove-Item -Recurse -Force $unz }
[IO.Compression.ZipFile]::ExtractToDirectory($zip, $unz)
Copy-Item -Path (Join-Path $unz '*') -Destination $dest -Recurse -Force
Remove-Item -Recurse -Force $tmp

$shell = New-Object -ComObject WScript.Shell
foreach ($dir in @([Environment]::GetFolderPath('Programs'), [Environment]::GetFolderPath('Desktop'))) {
    $lnk = $shell.CreateShortcut((Join-Path $dir 'Moonlight (fixed).lnk'))
    $lnk.TargetPath = Join-Path $dest 'Moonlight.exe'
    $lnk.WorkingDirectory = $dest
    $lnk.Save()
}
Write-Host "Installed to $dest" -ForegroundColor Green
Start-Process (Join-Path $dest 'Moonlight.exe')
