param(
    [string]$Configuration = "Release",
    [string]$BuildDir,
    [string]$PublishDir,
    [string]$WinDivertRuntimeDir,
    [switch]$NoPortable,
    [switch]$ReleasePackage
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$sourceDir = Join-Path $repoRoot "src_cplusplus"
$runtime = "win-x64"
$commit = ""
if ($ReleasePackage) {
    if ($NoPortable -or $Configuration -ne "Release") {
        throw "Release packages require the Release configuration and portable output."
    }
    $commit = git -C $repoRoot rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0) { throw "Could not identify the source commit." }
    $changes = git -C $repoRoot status --porcelain
    if ($LASTEXITCODE -ne 0 -or $changes) { throw "Release packages require a clean working tree." }
}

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

if ($ReleasePackage -and !$BuildDir) {
    $BuildDir = Join-Path $repoRoot ("artifacts/cplusplus/release-" + [guid]::NewGuid().ToString("N"))
} elseif ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $repoRoot "artifacts/cplusplus/PinProxy"
}
else {
    $BuildDir = Resolve-OutputPath -Path $BuildDir
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
$generators = (cmake -E capabilities | ConvertFrom-Json).generators.name
foreach ($candidate in @("Visual Studio 18 2026", "Visual Studio 17 2022")) {
    if ($candidate -notin $generators) { continue }
    $major = [int]($candidate.Split(" ")[2])
    if (& $vswhere -products '*' -prerelease -version "[$major,$($major+1))" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath) {
        $generator = $candidate
        break
    }
}
if (!$generator) { throw "Install Visual Studio 2022 or 2026 with the x64 C++ tools and a matching CMake generator." }
Invoke-Checked { cmake -S $sourceDir -B $BuildDir -G $generator -A x64 }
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
    if ($ReleasePackage) {
        $lock = Import-PowerShellDataFile (Join-Path $repoRoot 'tools/windivert/runtime.psd1')
        foreach ($name in $lock.Files.Keys) {
            if ((Get-FileHash -LiteralPath (Join-Path $windivertToolDir $name)).Hash -ne $lock.Files[$name]) {
                throw "WinDivert runtime file does not match the pinned archive: $name"
            }
        }
        if ((Get-AuthenticodeSignature -LiteralPath (Join-Path $windivertToolDir 'WinDivert64.sys')).Status -ne 'Valid') {
            throw "Driver signature check failed."
        }
    }
    if ((Test-Path -LiteralPath $PublishDir) -and (Get-ChildItem -LiteralPath $PublishDir -Force | Select-Object -First 1)) {
        throw "Choose an empty publish directory: $PublishDir"
    }
    New-Item -ItemType Directory -Force -Path $PublishDir | Out-Null

    $exeDir = Join-Path $BuildDir $Configuration
    $version = (Get-Item -LiteralPath (Join-Path $exeDir "PinProxy.exe")).VersionInfo.ProductVersion
    foreach ($name in @("PinProxy.exe", "PinProxy.WinDivert.exe")) {
        $file = Get-Item -LiteralPath (Join-Path $exeDir $name)
        if ($file.VersionInfo.ProductName -ne "PinProxy" -or $file.VersionInfo.OriginalFilename -ne $name -or
            $version -notmatch '^\d+\.\d+\.\d+$' -or $file.VersionInfo.ProductVersion -ne $version) {
            throw "Unexpected executable metadata: $name"
        }
        Copy-Item -LiteralPath $file.FullName -Destination $PublishDir
    }

    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert.dll") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert64.sys") -Destination $PublishDir -Force
    if (Test-Path -LiteralPath (Join-Path $windivertToolDir "WinDivert-runtime-manifest.txt")) {
        Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert-runtime-manifest.txt") -Destination $PublishDir -Force
    }

    Copy-Item -LiteralPath (Join-Path $repoRoot "LICENSE") -Destination $PublishDir
    Copy-Item -LiteralPath (Join-Path $repoRoot "README.md") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot "RELEASE.md") -Destination $PublishDir
    Copy-Item -LiteralPath (Join-Path $repoRoot "tools/windivert/LICENSE.txt") -Destination (Join-Path $PublishDir "WINDIVERT-LICENSE.txt")
    Copy-Item -LiteralPath (Join-Path $repoRoot "SECURITY-DESIGN.md") -Destination $PublishDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot "tools/windivert/README.md") -Destination (Join-Path $PublishDir "WINDIVERT-RUNTIME.txt") -Force

    $manifest = @(
        "PinProxy native portable package",
        "BuiltAt=$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss zzz'))",
        "Configuration=$Configuration",
        "Runtime=$runtime",
        "Version=$version",
        "Commit=$commit",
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
    $archiveName = if ($ReleasePackage) { "PinProxy-v$version-$runtime.zip" } else { "PinProxy-$runtime-$stamp.zip" }
    $zipPath = Join-Path $packageDir $archiveName
    [IO.Compression.ZipFile]::CreateFromDirectory($PublishDir, $zipPath)
    $sha = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath "$zipPath.sha256" -Value "$sha  $archiveName" -Encoding ascii
    Write-Host "SHA256: $sha"

    Write-Host "Native portable directory: $PublishDir"
    Write-Host "Native portable zip: $zipPath"
}
