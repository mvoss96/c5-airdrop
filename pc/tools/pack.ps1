# Build the Windows installer with Velopack from a finished Release build.
# Usage (from a Visual Studio developer shell, with vpk on PATH):
#   pwsh pc/tools/pack.ps1 -Build pc/build -Firmware firmware/out/firmware.tgz -Out pc/releases
# Writes Setup.exe, the full package and the release feed into -Out. A dev version
# ("0.9.0-dev.1") goes into Velopack's channel "dev", with the dev icon; others into "win".
param(
    [Parameter(Mandatory)] [string] $Build,     # CMake build folder with c5airdrop.exe
    [Parameter(Mandatory)] [string] $Firmware,  # firmware package the program ships
    [Parameter(Mandatory)] [string] $Out
)
$ErrorActionPreference = 'Stop'
$pc = Split-Path $PSScriptRoot -Parent
$version = (Get-Content "$pc/VERSION" -TotalCount 1).Trim()
$publish = Join-Path $Build 'publish'
$dev = $version.Contains('-dev')
$channel = if ($dev) { 'dev' } else { 'win' }
$icon = if ($dev) { "$pc/windows/app-dev.ico" } else { "$pc/windows/app.ico" }

# The program, its DLLs, the C++ runtime next to it (no administrator needed), and the
# firmware package.
Remove-Item $publish -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $publish, "$publish/firmware" | Out-Null
foreach ($f in 'c5airdrop.exe', 'velopack_libc.dll', 'libssl-3-x64.dll', 'libcrypto-3-x64.dll',
               'z.dll') {
    Copy-Item (Join-Path $Build $f) $publish
}
$crt = Get-ChildItem "$env:VCToolsRedistDir/x64/Microsoft.VC14*.CRT" | Select-Object -First 1
if (-not $crt) { throw 'VC runtime not found: run from a Visual Studio developer shell' }
foreach ($f in 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    Copy-Item (Join-Path $crt.FullName $f) $publish
}
Copy-Item $Firmware "$publish/firmware/firmware.tgz"

vpk pack --packId C5AirDrop --packVersion $version --packDir $publish --mainExe c5airdrop.exe `
    --packTitle 'C5 AirDrop' --packAuthors 'C5 AirDrop' --icon $icon --channel $channel `
    --shortcuts StartMenuRoot --outputDir $Out
if ($LASTEXITCODE -ne 0) { throw "vpk pack failed ($LASTEXITCODE)" }

# Setup and portable zip with the version in their names. vpk upload takes the files
# listed in assets.<channel>.json, so the names are replaced there too.
$assets = Join-Path $Out "assets.$channel.json"
$list = Get-Content $assets -Raw
foreach ($kind in 'Setup.exe', 'Portable.zip') {
    $old = "C5AirDrop-$channel-$kind"
    $new = "C5AirDrop-$version-$channel-$kind"
    Rename-Item (Join-Path $Out $old) $new
    if (-not $list.Contains("`"$old`"")) { throw "$old not in $assets" }
    $list = $list.Replace("`"$old`"", "`"$new`"")
}
Set-Content $assets $list -NoNewline
