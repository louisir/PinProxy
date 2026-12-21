param(
    [string]$Version = "2.2.2",
    [string]$Variant = "A",
    [string]$OutputDir,
    [ValidatePattern('^[0-9a-fA-F]{64}$')]
    [string]$ArchiveSHA256
)

$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$lock = Import-PowerShellDataFile (Join-Path $scriptDir "runtime.psd1")
if ($Version -eq $lock.Version -and $Variant -eq $lock.Variant) {
    $ArchiveSHA256 = $lock.ArchiveSHA256
} elseif (!$ArchiveSHA256) {
    throw "Supply the verified -ArchiveSHA256 for a non-default WinDivert archive."
}
if ($Version -notmatch '^[0-9]+(\.[0-9]+){2}$' -or $Variant -notmatch '^[A-Z]$') {
    throw "Invalid WinDivert version or variant."
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $scriptDir "runtime"
}
elseif (-not [System.IO.Path]::IsPathRooted($OutputDir)) {
    $OutputDir = Join-Path (Get-Location) $OutputDir
}

$archiveName = "WinDivert-$Version-$Variant.zip"
$url = "https://github.com/basil00/WinDivert/releases/download/v$Version/$archiveName"
$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) "PinProxy-windivert-$([guid]::NewGuid().ToString('N'))"
$archivePath = Join-Path $tempRoot $archiveName
$extractDir = Join-Path $tempRoot "extract"

New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null
New-Item -ItemType Directory -Force -Path $extractDir | Out-Null
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

try {
    Write-Host "Downloading $url"
    Invoke-WebRequest -Uri $url -OutFile $archivePath

    $archiveHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $archivePath).Hash
    if ($archiveHash -ne $ArchiveSHA256) {
        throw "Unexpected WinDivert archive hash: $archiveHash"
    }
    Expand-Archive -LiteralPath $archivePath -DestinationPath $extractDir -Force

    $dll = Get-ChildItem -Path $extractDir -Recurse -Filter WinDivert.dll |
        Where-Object { $_.FullName -match '[\\/]x64[\\/]' } |
        Select-Object -First 1
    $sys = Get-ChildItem -Path $extractDir -Recurse -Filter WinDivert64.sys |
        Where-Object { $_.FullName -match '[\\/]x64[\\/]' } |
        Select-Object -First 1

    if ($null -eq $dll) {
        throw "WinDivert.dll for x64 was not found in $archiveName"
    }
    if ($null -eq $sys) {
        throw "WinDivert64.sys for x64 was not found in $archiveName"
    }

    Copy-Item -LiteralPath $dll.FullName -Destination (Join-Path $OutputDir "WinDivert.dll") -Force
    Copy-Item -LiteralPath $sys.FullName -Destination (Join-Path $OutputDir "WinDivert64.sys") -Force

    $dllHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $OutputDir "WinDivert.dll")).Hash
    $sysHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $OutputDir "WinDivert64.sys")).Hash

    $manifest = @(
        "Source=$url",
        "Version=$Version",
        "Variant=$Variant",
        "DownloadedAt=$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss zzz'))",
        "ArchiveSHA256=$archiveHash",
        "WinDivert.dll SHA256=$dllHash",
        "WinDivert64.sys SHA256=$sysHash"
    )
    Set-Content -LiteralPath (Join-Path $OutputDir "WinDivert-runtime-manifest.txt") -Value $manifest -Encoding UTF8

    Write-Host "WinDivert runtime written to $OutputDir"
    Write-Host "Archive SHA256: $archiveHash"
}
finally {
    if (Test-Path -LiteralPath $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}
