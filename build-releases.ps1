<#
.SYNOPSIS
    Builds and packages every native Windows target, or just the requested architectures.

.DESCRIPTION
    Each architecture is built with MSBuild and then handed to packaging\build.ps1, which turns it
    into a standalone EXE, a per-user MSI and a portable ZIP under artifacts\releases\<version>.

    The output directory of a version is cleared before the run, so a partial rebuild cannot mix
    artifacts of different architectures or configurations.
#>
[CmdletBinding()]
param(
    [ValidateSet("x86","x64","x86_64","arm64")]
    [string[]]$Architecture = @("x86","x64","arm64"),
    [string]$Version,
    [ValidateSet("Debug","Release")][string]$Configuration = "Release",
    [string]$WixBin = $env:WIX,
    [switch]$AllowUnverifiedWix
)

$ErrorActionPreference = "Stop"

$root = $PSScriptRoot
$Version = & "$root/tools/resolve-version.ps1" -Manifest "$root/vcpkg.json" -Version $Version

$targets = @($Architecture | ForEach-Object { if ($_ -eq "x86_64") { "x64" } else { $_.ToLowerInvariant() } } | Select-Object -Unique)
$platforms = @{ x86 = "x86"; x64 = "x64"; arm64 = "ARM64" }

# --- locate Visual Studio -------------------------------------------------
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path -LiteralPath $vswhere)) { throw "vswhere.exe was not found. Install Visual Studio 2022 or newer." }

# The ARM64 cross compiler is only required when an ARM64 target is requested.
# vswhere takes several -requires values as separate arguments.
$requires = @("Microsoft.VisualStudio.Component.VC.Tools.x86.x64")
if ($targets -contains "arm64") { $requires += "Microsoft.VisualStudio.Component.VC.Tools.ARM64" }
$vsArgs = @("-latest", "-products", "*", "-requires") + $requires

$installation = & $vswhere @vsArgs -format value -property installationPath | Select-Object -First 1
if (!$installation) {
    $baseInstallation = & $vswhere -latest -products "*" -format value -property installationPath | Select-Object -First 1
    if ($targets -contains "arm64" -and $baseInstallation) {
        $errorMsg = "Visual Studio was found, but the required ARM64 build tools are not installed.`n"
        $errorMsg += "To add ARM64 support:`n"
        $errorMsg += "1. Open Visual Studio Installer`n"
        $errorMsg += "2. Click Modify on your Visual Studio installation`n"
        $errorMsg += "3. Go to Individual components`n"
        $errorMsg += "4. Search for 'ARM64' and select 'MSVC v145 - VS 2026 ARM64/ARM64EC build tools'`n"
        $errorMsg += "5. Click Modify to install the component`n"
        $errorMsg += "`nOr skip ARM64 by running: .\build-releases.ps1 -Architecture x86 -Architecture x64"
        throw $errorMsg
    } else {
        throw "Visual Studio with the required C++ components was not found ($($requires -join ', ')). Install the Desktop development with C++ workload."
    }
}
Write-Host "Visual Studio: $installation"

$msbuild = & $vswhere @vsArgs -find "MSBuild\Current\Bin\amd64\MSBuild.exe" | Select-Object -First 1
if (!$msbuild) { throw "MSBuild was not found. Install the Visual Studio C++ desktop workload." }

# --- prepare the output directories ---------------------------------------
$work = Join-Path $root "artifacts/build/$Configuration"
$output = Join-Path $root "artifacts/releases/$Version"
if (Test-Path -LiteralPath $output) {
    Write-Host "Removing the previous release output $output"
    Remove-Item -LiteralPath $output -Recurse -Force
}
New-Item -Type Directory -Path $output -Force | Out-Null

foreach ($arch in $targets) {
    $bin = Join-Path $work "$arch/bin"
    $obj = Join-Path $work "$arch/obj"
    Write-Host "Building $Configuration for $arch"
    & $msbuild "$root/MPCHC-Scrobbler.slnx" /m /nologo /v:minimal "/p:AppVersion=$Version" "/p:Configuration=$Configuration" "/p:Platform=$($platforms[$arch])" "/p:OutDir=$bin/" "/p:IntDir=$obj/"
    if ($LASTEXITCODE -ne 0) { throw "MSBuild failed for $arch ($LASTEXITCODE)." }

    & "$root/packaging/build.ps1" -Architecture $arch -Version $Version -Configuration $Configuration -ReleaseDir $bin -OutputDir $output -WixBin $WixBin -AllowUnverifiedWix:$AllowUnverifiedWix
    if ($LASTEXITCODE -ne 0) { throw "packaging/build.ps1 failed for $arch ($LASTEXITCODE)." }
}

Write-Host "Release $Version is ready in $output"
exit 0
