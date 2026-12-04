<#
.SYNOPSIS
    Downloads the pinned WiX Toolset 3 release into tools\wix and returns its tools directory.

.DESCRIPTION
    The WiX toolchain is a build input, so it is fetched from a pinned release asset instead of
    being picked up from a random directory on the machine. The download is verified against
    $env:WIX_SHA256 when one is supplied. No hash constant is baked into this file on purpose:
    a wrong constant would break every build, so an unverified download requires -AllowUnverified.

    The script is idempotent: an already extracted toolchain is returned immediately, and an
    already downloaded archive is reused when it matches the expected hash.

.EXAMPLE
    .\tools\fetch-wix.ps1
    Returns the directory that holds candle.exe and light.exe.

.EXAMPLE
    $env:WIX_SHA256 = "0123..."; .\tools\fetch-wix.ps1
    Downloads the pinned release and verifies its SHA-256.
#>
[CmdletBinding()]
param(
    [string]$Version = "3.14.1",
    [string]$InstallRoot,
    [string]$ExpectedSha256 = $env:WIX_SHA256,
    [switch]$AllowUnverified,
    [int]$TimeoutSec = 900
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if (!$InstallRoot) { $InstallRoot = Join-Path $repoRoot "tools/wix" }
$InstallRoot = [IO.Path]::GetFullPath($InstallRoot)

$packageName = "wix.$Version.nupkg"
$archive = Join-Path $InstallRoot $packageName
$extractRoot = Join-Path $InstallRoot "wix-$Version"
$toolsDir = Join-Path $extractRoot "tools"

# Pinned sources for the WiX Toolset 3.14.1 NuGet package. The NuGet flat container serves the
# immutable package of the given version; the GitHub release asset is kept as a fallback.
$urls = @(
    "https://api.nuget.org/v3-flatcontainer/wix/$Version/wix.$Version.nupkg",
    "https://github.com/wixtoolset/wix/releases/download/wix$($Version -replace '\.', '')rtm/wix.$Version.zip.nupkg"
)

function Get-WixTools([string]$Dir) {
    if (!$Dir) { return $null }
    $candle = Join-Path $Dir "candle.exe"
    $light = Join-Path $Dir "light.exe"
    if ((Test-Path -LiteralPath $candle) -and (Test-Path -LiteralPath $light)) {
        return (Resolve-Path -LiteralPath $Dir).Path
    }
    return $null
}

function Get-ArchiveHash([string]$Path) {
    if (!(Test-Path -LiteralPath $Path)) { return $null }
    try { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToUpperInvariant() }
    catch { return $null }
}

$existing = Get-WixTools $toolsDir
if ($existing) {
    Write-Verbose "WiX $Version is already available at $existing"
    Write-Output $existing
    exit 0
}

New-Item -Type Directory -Path $InstallRoot -Force | Out-Null

$expected = if ($ExpectedSha256) { $ExpectedSha256.Trim().ToUpperInvariant() } else { $null }

# --- download -------------------------------------------------------------
# An archive that is already present is reused when it matches the expected hash.
$needDownload = $true
if (Test-Path -LiteralPath $archive) {
    $known = Get-ArchiveHash $archive
    if ($known -and $expected -and $known -eq $expected) {
        Write-Verbose "Reusing the verified archive $archive"
        $needDownload = $false
    } elseif (!$known -and !$expected -and $AllowUnverified) {
        Write-Verbose "Reusing the existing archive $archive"
        $needDownload = $false
    }
}

if ($needDownload) {
    # Windows PowerShell 5.1 may still negotiate TLS 1.0, which the hosts reject.
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    } catch {
        Write-Verbose "Could not raise the TLS version: $($_.Exception.Message)"
    }
    $partial = "$archive.partial"
    $failures = @()
    $downloaded = $false
    foreach ($url in $urls) {
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force }
        try {
            Write-Verbose "Downloading $url"
            $saved = $ProgressPreference
            $ProgressPreference = "SilentlyContinue"
            try {
                Invoke-WebRequest -Uri $url -OutFile $partial -UseBasicParsing -TimeoutSec $TimeoutSec
            } finally {
                $ProgressPreference = $saved
            }
            if (!(Test-Path -LiteralPath $partial)) { throw "The download did not produce $partial." }
            if ((Get-Item -LiteralPath $partial).Length -lt 1048576) { throw "The downloaded package is implausibly small." }
            Move-Item -LiteralPath $partial -Destination $archive -Force
            $downloaded = $true
            break
        } catch {
            $failures += "$url : $($_.Exception.Message)"
            Write-Verbose "Download from $url failed: $($_.Exception.Message)"
        }
    }
    if (!$downloaded) {
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue }
        throw "Could not download $packageName. Tried:`n$($failures -join "`n")"
    }
}

# --- verify ---------------------------------------------------------------
if ($expected) {
    $actual = Get-ArchiveHash $archive
    if ($actual -ne $expected) {
        throw "SHA-256 mismatch for $packageName. Expected $expected but got $actual."
    }
    Write-Verbose "SHA-256 verified: $actual"
} else {
    $actual = Get-ArchiveHash $archive
    Write-Warning "WARNING: no expected SHA-256 was supplied for $packageName, so the download cannot be verified. Its SHA-256 is $actual."
    if (!$AllowUnverified) {
        throw "Refusing to continue with an unverified WiX download. Set `$env:WIX_SHA256 to the expected SHA-256 of the package, or re-run with -AllowUnverified."
    }
    Write-Warning "WARNING: continuing with an UNVERIFIED WiX download because -AllowUnverified was specified."
}

# --- extract --------------------------------------------------------------
# Expand-Archive only accepts .zip files, so the nupkg is copied to a temporary .zip first.
$zip = Join-Path $InstallRoot "$packageName.zip"
try {
    Copy-Item -LiteralPath $archive -Destination $zip -Force
    if (Test-Path -LiteralPath $extractRoot) { Remove-Item -LiteralPath $extractRoot -Recurse -Force }
    New-Item -Type Directory -Path $extractRoot -Force | Out-Null
    Expand-Archive -LiteralPath $zip -DestinationPath $extractRoot -Force
} finally {
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue }
}

$resolved = Get-WixTools $toolsDir
if (!$resolved) {
    $found = Get-ChildItem -LiteralPath $extractRoot -Recurse -Filter "candle.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { $resolved = $found.Directory.FullName }
}
if (!$resolved) { throw "The WiX package for $Version did not contain candle.exe and light.exe." }

Write-Verbose "WiX $Version is ready at $resolved"
Write-Output $resolved
exit 0
