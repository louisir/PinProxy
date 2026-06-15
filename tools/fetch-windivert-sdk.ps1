$Version = "2.2.2"
$Variant = "A"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$sdkDir = Join-Path $scriptDir "windivert/sdk"
$includeDir = Join-Path $sdkDir "include"
$libDir = Join-Path $sdkDir "lib"

New-Item -ItemType Directory -Force -Path $sdkDir | Out-Null
New-Item -ItemType Directory -Force -Path $includeDir | Out-Null
New-Item -ItemType Directory -Force -Path $libDir | Out-Null

$archiveName = "WinDivert-$Version-$Variant.zip"
$url = "https://github.com/basil00/WinDivert/releases/download/v$Version/$archiveName"
$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) "antigravity-windivert-sdk-$([guid]::NewGuid().ToString('N'))"
$archivePath = Join-Path $tempRoot $archiveName
$extractDir = Join-Path $tempRoot "extract"

New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null
New-Item -ItemType Directory -Force -Path $extractDir | Out-Null

try {
    Write-Host "Downloading $url for SDK"
    Invoke-WebRequest -Uri $url -OutFile $archivePath

    Write-Host "Extracting archive..."
    Expand-Archive -LiteralPath $archivePath -DestinationPath $extractDir -Force

    $header = Get-ChildItem -Path $extractDir -Recurse -Filter windivert.h | Select-Object -First 1
    $lib = Get-ChildItem -Path $extractDir -Recurse -Filter WinDivert.lib |
        Where-Object { $_.FullName -match '[\\/]x64[\\/]' } |
        Select-Object -First 1

    if ($null -eq $header) { throw "windivert.h not found in archive" }
    if ($null -eq $lib) { throw "WinDivert.lib x64 not found in archive" }

    Copy-Item -LiteralPath $header.FullName -Destination (Join-Path $includeDir "windivert.h") -Force
    Copy-Item -LiteralPath $lib.FullName -Destination (Join-Path $libDir "WinDivert.lib") -Force

    Write-Host "Successfully extracted SDK to $sdkDir"
}
finally {
    if (Test-Path -LiteralPath $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}
