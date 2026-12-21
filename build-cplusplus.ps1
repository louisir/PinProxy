param(
    [string]$Configuration = "Release",
    [string]$BuildDir,
    [string]$PublishDir,
    [string]$WinDivertRuntimeDir,
    [switch]$NoPortable
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$sourceDir = Join-Path $repoRoot "src_cplusplus"
$runtime = "win-x64"

function Invoke-Checked {
    param(
        [Parameter(Mandatory = $true)]
        [scriptblock]$Command
    )

    & $Command
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed with exit code $LASTEXITCODE"
    }
}

function Resolve-OutputPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }

    return [System.IO.Path]::GetFullPath((Join-Path $repoRoot $Path))
}

function Test-WinDivertRuntimeDirectory {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    return (Test-Path -LiteralPath (Join-Path $Path "WinDivert.dll")) -and
        (Test-Path -LiteralPath (Join-Path $Path "WinDivert64.sys"))
}

function Resolve-WinDivertRuntimeDirectory {
    if (-not [string]::IsNullOrWhiteSpace($WinDivertRuntimeDir)) {
        $candidate = Resolve-OutputPath -Path $WinDivertRuntimeDir
        if (Test-WinDivertRuntimeDirectory -Path $candidate) {
            return $candidate
        }

        throw "WinDivert runtime directory is incomplete: $candidate. Required files: WinDivert.dll, WinDivert64.sys"
    }

    $candidate = Join-Path $repoRoot "tools/windivert/runtime"
    if (Test-WinDivertRuntimeDirectory -Path $candidate) {
        return $candidate
    }

    throw "WinDivert runtime is missing. Run tools/windivert/fetch-windivert.ps1 or pass -WinDivertRuntimeDir <dir>."
}

if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $repoRoot "artifacts/cplusplus/PinProxy"
}
else {
    $BuildDir = Resolve-OutputPath -Path $BuildDir
}

Invoke-Checked { cmake -S $sourceDir -B $BuildDir -G "Visual Studio 18 2026" -A x64 }
Invoke-Checked { cmake --build $BuildDir --config $Configuration --parallel }
Invoke-Checked { ctest --test-dir $BuildDir -C $Configuration --output-on-failure --no-tests=error }

if (-not $NoPortable) {
    if ([string]::IsNullOrWhiteSpace($PublishDir)) {
        $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
        $PublishDir = Join-Path $repoRoot "artifacts/portable-native/PinProxy-$runtime-$stamp"
    }
    else {
        $PublishDir = Resolve-OutputPath -Path $PublishDir
    }

    $windivertToolDir = Resolve-WinDivertRuntimeDirectory
    if ((Test-Path -LiteralPath $PublishDir) -and (Get-ChildItem -LiteralPath $PublishDir -Force | Select-Object -First 1)) {
        throw "Choose an empty publish directory: $PublishDir"
    }
    New-Item -ItemType Directory -Force -Path $PublishDir | Out-Null

    $exeDir = Join-Path $BuildDir $Configuration
    foreach ($name in @("PinProxy.exe", "PinProxy.WinDivert.exe")) {
        $file = Get-Item -LiteralPath (Join-Path $exeDir $name)
        if ($file.VersionInfo.ProductName -ne "PinProxy" -or $file.VersionInfo.OriginalFilename -ne $name) {
            throw "Unexpected executable metadata: $name"
        }
        Copy-Item -LiteralPath $file.FullName -Destination $PublishDir
    }

    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert.dll") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert64.sys") -Destination $PublishDir -Force
    if (Test-Path -LiteralPath (Join-Path $windivertToolDir "WinDivert-runtime-manifest.txt")) {
        Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert-runtime-manifest.txt") -Destination $PublishDir -Force
    }

    Copy-Item -LiteralPath (Join-Path $repoRoot "README.md") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot "SECURITY-DESIGN.md") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot "tools/windivert/README.md") -Destination (Join-Path $PublishDir "WINDIVERT-RUNTIME.txt") -Force

    $manifest = @(
        "PinProxy native portable package",
        "BuiltAt=$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss zzz'))",
        "Configuration=$Configuration",
        "Runtime=$runtime",
        "",
        "Executables:",
        "- PinProxy.exe",
        "- PinProxy.WinDivert.exe",
        "",
        "Publish layout:",
        "Native C++ executables with official WinDivert runtime files."
    )
    Set-Content -LiteralPath (Join-Path $PublishDir "PORTABLE-MANIFEST.txt") -Value $manifest -Encoding UTF8

    $packageDir = Join-Path $repoRoot "artifacts/packages"
    New-Item -ItemType Directory -Force -Path $packageDir | Out-Null
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $zipPath = Join-Path $packageDir "PinProxy-$runtime-$stamp.zip"
    Compress-Archive -Path (Join-Path $PublishDir "*") -DestinationPath $zipPath -CompressionLevel Optimal -Force

    Write-Host "Native portable directory: $PublishDir"
    Write-Host "Native portable zip: $zipPath"
}
