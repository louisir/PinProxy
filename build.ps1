param(
    [string]$Configuration = "Release",
    [switch]$SkipTests,
    [switch]$Publish,
    [string]$PublishDir,
    [string]$WinDivertRuntimeDir,
    [switch]$NoPortable
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$trayProject = Join-Path $repoRoot "src_csharp/PinProxy.Tray/PinProxy.Tray.csproj"
$winDivertProject = Join-Path $repoRoot "src_csharp/PinProxy.WinDivert/PinProxy.WinDivert.csproj"
$testProject = Join-Path $repoRoot "tests/PinProxy.Tests/PinProxy.Tests.csproj"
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

function Invoke-PublishProject {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Project,

        [Parameter(Mandatory = $true)]
        [string]$OutputDirectory
    )

    Invoke-Checked { dotnet publish $Project `
        -c $Configuration `
        -r $runtime `
        --self-contained true `
        -p:PublishSingleFile=false `
        -p:DebugType=None `
        -p:DebugSymbols=false `
        -p:PublishSymbols=false `
        -o $OutputDirectory }
}

function Copy-IfExists {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Source,

        [Parameter(Mandatory = $true)]
        [string]$Destination
    )

    if (Test-Path -LiteralPath $Source) {
        Copy-Item -LiteralPath $Source -Destination $Destination -Force
    }
}

function Resolve-WinDivertRuntimeDirectory {
    if (-not [string]::IsNullOrWhiteSpace($WinDivertRuntimeDir)) {
        $candidate = Resolve-OutputPath -Path $WinDivertRuntimeDir
        if (Test-WinDivertRuntimeDirectory -Path $candidate) {
            return $candidate
        }

        throw "WinDivert runtime directory is incomplete: $candidate. Required files: WinDivert.dll, WinDivert64.sys"
    }

    $candidates = @(
        (Join-Path $repoRoot "tools/windivert/runtime"),
        (Join-Path $repoRoot "tools/windivert")
    )

    foreach ($candidate in $candidates) {
        if (Test-WinDivertRuntimeDirectory -Path $candidate) {
            return $candidate
        }
    }

    throw "WinDivert runtime is missing. Run tools/windivert/fetch-windivert.ps1 or pass -WinDivertRuntimeDir <dir>. Required files: WinDivert.dll, WinDivert64.sys"
}

function Test-WinDivertRuntimeDirectory {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    return (Test-Path -LiteralPath (Join-Path $Path "WinDivert.dll")) -and
        (Test-Path -LiteralPath (Join-Path $Path "WinDivert64.sys"))
}

function New-PortablePackage {
    param(
        [Parameter(Mandatory = $true)]
        [string]$OutputDirectory
    )

    if ((Test-Path -LiteralPath $OutputDirectory) -and
        (Get-ChildItem -LiteralPath $OutputDirectory -Force | Select-Object -First 1)) {
        throw "Publish directory is not empty. Choose a new directory: $OutputDirectory"
    }

    New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null

    Invoke-PublishProject -Project $trayProject -OutputDirectory $OutputDirectory
    Invoke-PublishProject -Project $winDivertProject -OutputDirectory $OutputDirectory

    Get-ChildItem -LiteralPath $OutputDirectory -Filter *.pdb -File -ErrorAction SilentlyContinue |
        Remove-Item -Force

    Copy-Item -LiteralPath (Join-Path $repoRoot "LICENSE") -Destination $OutputDirectory
    Copy-IfExists -Source (Join-Path $repoRoot "README.md") -Destination $OutputDirectory
    Copy-IfExists -Source (Join-Path $repoRoot "RELEASE.md") -Destination $OutputDirectory
    Copy-IfExists -Source (Join-Path $repoRoot "tools/windivert/LICENSE.txt") -Destination (Join-Path $OutputDirectory "WINDIVERT-LICENSE.txt")
    Copy-IfExists -Source (Join-Path $repoRoot "SECURITY-DESIGN.md") -Destination $OutputDirectory
    Copy-IfExists -Source (Join-Path $repoRoot "tools/windivert/README.md") -Destination (Join-Path $OutputDirectory "WINDIVERT-RUNTIME.txt")

    $windivertToolDir = Resolve-WinDivertRuntimeDirectory
    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert.dll") -Destination $OutputDirectory -Force
    Copy-Item -LiteralPath (Join-Path $windivertToolDir "WinDivert64.sys") -Destination $OutputDirectory -Force
    Copy-IfExists -Source (Join-Path $windivertToolDir "WinDivert-runtime-manifest.txt") -Destination $OutputDirectory

    $commit = ""
    try {
        $commit = (& git -C $repoRoot rev-parse --short HEAD 2>$null)
    }
    catch {
        $commit = ""
    }

    $manifest = @(
        "PinProxy .NET portable package",
        "BuiltAt=$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss zzz'))",
        "Configuration=$Configuration",
        "Runtime=$runtime",
        "Commit=$commit",
        "",
        "Executables:",
        "- PinProxy.exe",
        "- PinProxy.WinDivert.exe",
        "",
        "Publish layout:",
        "Self-contained folder publish. The two executables share the runtime files in this directory.",
        "",
        "WinDivert runtime:",
        "Place official WinDivert.dll and WinDivert64.sys next to PinProxy.WinDivert.exe if they are not already included."
    )
    Set-Content -LiteralPath (Join-Path $OutputDirectory "PORTABLE-MANIFEST.txt") -Value $manifest -Encoding UTF8

    $packageDir = Join-Path $repoRoot "artifacts/packages"
    New-Item -ItemType Directory -Force -Path $packageDir | Out-Null

    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $zipPath = Join-Path $packageDir "PinProxy-dotnet-$runtime-$stamp.zip"
    Compress-Archive -Path (Join-Path $OutputDirectory "*") -DestinationPath $zipPath -CompressionLevel Optimal -Force

    Write-Host "Portable directory: $OutputDirectory"
    Write-Host "Portable zip: $zipPath"
}

Invoke-Checked { dotnet build $trayProject -c $Configuration }
Invoke-Checked { dotnet build $winDivertProject -c $Configuration }

if (-not $SkipTests) {
    Invoke-Checked { dotnet run --project $testProject -c $Configuration }
}

if (-not $NoPortable -or $Publish) {
    if ([string]::IsNullOrWhiteSpace($PublishDir)) {
        $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
        $publishDir = Join-Path $repoRoot "artifacts/portable/PinProxy-dotnet-$runtime-$stamp"
    }
    else {
        $publishDir = Resolve-OutputPath -Path $PublishDir
    }

    New-PortablePackage -OutputDirectory $publishDir
}
