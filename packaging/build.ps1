<#
.SYNOPSIS
    Packages one architecture of MPCHC-Scrobbler as a standalone EXE, a per-user MSI and a portable ZIP.

.DESCRIPTION
    The target architecture must already be built. Pass -ReleaseDir when the output directory was
    overridden, otherwise $arch\$Configuration below the repository root is used.

    The WiX toolchain is taken from -WixBin, from the WIX environment variable or - in that order -
    downloaded by tools\fetch-wix.ps1, which pins the release asset and verifies its SHA-256 when
    $env:WIX_SHA256 is set.

    The script verifies its own output: the MSI must exist and be larger than 100 KB, and the
    portable ZIP must contain the executable, portable.flag, ThirdPartyNotices.txt and the
    lang\ placeholder. A packaging problem fails the build instead of shipping a broken package.
#>
[CmdletBinding()]
param(
    [string]$ReleaseDir,
    [string]$Version = "0.1.0",
    [string]$WixBin = $env:WIX,
    [ValidateSet("x86","x64","x86_64","arm64")][string]$Architecture = "x64",
    [ValidateSet("Debug","Release")][string]$Configuration = "Release",
    [string]$OutputDir,
    [switch]$AllowUnverifiedWix
)

$ErrorActionPreference = "Stop"

$root = (Resolve-Path "$PSScriptRoot/..").Path
$arch = $Architecture.ToLowerInvariant()
if ($arch -eq "x86_64") { $arch = "x64" }
if (!$ReleaseDir) { $ReleaseDir = Join-Path $root "$arch/$Configuration" }
$out = if ($OutputDir) { [IO.Path]::GetFullPath($OutputDir) } else { Join-Path $root "$arch/packages" }
$machine = @{ x86 = 0x014c; x64 = 0x8664; arm64 = 0xaa64 }[$arch]
$name = "MPCHC-Scrobbler-$Version-$arch"
$msiName = "$name.msi"
$zipName = "$name-portable.zip"

function Assert-TargetBinary([string]$Path) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne $machine) {
            throw "Expected a native $arch PE file: $Path"
        }
    } finally { $reader.Dispose() }
}

# Runs a native tool and turns a non-zero exit code into a terminating error.
function Invoke-Native([string]$File, [string[]]$Arguments, [string]$What) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = & $File @Arguments 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $saved
    }
    foreach ($line in @($output)) { Write-Host ("    " + $line) }
    if ($code -ne 0) { throw "$What failed with exit code $code." }
}

function Test-WixBin([string]$Dir) {
    if (!$Dir) { return $false }
    return (Test-Path -LiteralPath (Join-Path $Dir "candle.exe")) -and (Test-Path -LiteralPath (Join-Path $Dir "light.exe"))
}

if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "Version must use major.minor.build." }

# --- locate the WiX toolchain --------------------------------------------
$wixRoot = $null
if ($WixBin) {
    # An explicit -WixBin (or $env:WIX) wins and is never silently replaced.
    foreach ($candidate in @($WixBin, (Join-Path $WixBin "bin"))) {
        if (Test-WixBin $candidate) { $wixRoot = (Resolve-Path -LiteralPath $candidate).Path; break }
    }
    if (!$wixRoot) { throw "The WiX directory does not hold candle.exe and light.exe: $WixBin" }
} else {
    $wixCandidates = @((Join-Path $root "tools/wix/wix-3.14.1/tools"), (Join-Path $root "x64/wix-3.14.1/tools"))
    foreach ($candidate in $wixCandidates) {
        if (Test-WixBin $candidate) { $wixRoot = (Resolve-Path -LiteralPath $candidate).Path; break }
        $bin = Join-Path $candidate "bin"
        if (Test-WixBin $bin) { $wixRoot = (Resolve-Path -LiteralPath $bin).Path; break }
    }
    if (!$wixRoot) {
        $fetch = Join-Path $root "tools/fetch-wix.ps1"
        if (!(Test-Path -LiteralPath $fetch)) {
            throw "WiX 3 is required. Pass -WixBin with the directory that holds candle.exe and light.exe, or restore tools/fetch-wix.ps1. Tried: $($wixCandidates -join ', ')"
        }
        Write-Host "WiX 3 was not found, fetching the pinned toolchain."
        $fetchArgs = @{}
        if ($AllowUnverifiedWix) { $fetchArgs["AllowUnverified"] = $true }
        $fetched = & $fetch @fetchArgs
        if ($LASTEXITCODE -ne 0) { throw "tools/fetch-wix.ps1 failed with exit code $LASTEXITCODE." }
        $fetchedDir = @($fetched | Where-Object { $_ -is [string] -and $_ }) | Select-Object -Last 1
        if (!$fetchedDir -or !(Test-WixBin $fetchedDir)) { throw "tools/fetch-wix.ps1 did not return a usable WiX tools directory." }
        $wixRoot = (Resolve-Path -LiteralPath $fetchedDir).Path
    }
}
if (!(Test-Path -LiteralPath (Join-Path $wixRoot "WixUIExtension.dll"))) {
    throw "WixUIExtension.dll was not found in $wixRoot. light.exe needs it next to it for the installer UI."
}
Write-Host "WiX tools: $wixRoot"

# --- stage the payload ----------------------------------------------------
$stage = Join-Path $out ([guid]::NewGuid().ToString())
$payload = Join-Path $stage "payload"
New-Item -Type Directory -Path $payload -Force | Out-Null
try {
    $sourceExe = Join-Path $ReleaseDir "MPCHC-Scrobbler.exe"
    if (!(Test-Path -LiteralPath $sourceExe)) { throw "The executable was not found: $sourceExe" }
    $exe = Join-Path $payload "MPCHC-Scrobbler.exe"
    Copy-Item -LiteralPath $sourceExe -Destination $exe -Force
    Assert-TargetBinary $exe

    $share = Join-Path $root "vcpkg_installed/$arch-windows-static/$arch-windows-static/share"
    $notices = foreach ($lib in "cjson","zstd") { $lib; Get-Content -Raw -LiteralPath "$share/$lib/copyright" }
    Set-Content -Encoding utf8 -LiteralPath "$payload/ThirdPartyNotices.txt" -Value $notices

    # The bundled English and Simplified Chinese packs are embedded in the EXE as resources.
    # This folder is where a user drops their own .json language pack, so it ships with a
    # placeholder file: WiX needs a File row for the folder and Compress-Archive drops empty
    # directories. It is created before candle runs so it ends up in the MSI payload as well.
    $langDir = Join-Path $payload "lang"
    New-Item -Type Directory -Path $langDir -Force | Out-Null
    $langText = @"
Custom language packs
====================

Drop a *.json language pack into this folder and restart MPCHC-Scrobbler to use it.
The file name selects the language, for example en.json or zh-CN.json, and the JSON
keys are the string IDs listed in ui_strings.def.

The bundled English and Simplified Chinese packs are embedded in MPCHC-Scrobbler.exe,
so this folder may stay empty unless you add your own translation.
"@
    [IO.File]::WriteAllText((Join-Path $langDir "README.txt"), $langText, (New-Object Text.UTF8Encoding $false))

    # --- build the MSI ---------------------------------------------------
    Invoke-Native (Join-Path $wixRoot "candle.exe") @(
        "-nologo", "-arch", $arch,
        "-dVersion=$Version", "-dPayload=$payload", "-dIcon=$root/MPCHC-Scrobbler.ico",
        "-out", (Join-Path $stage "installer.wixobj"),
        (Join-Path $PSScriptRoot "installer.wxs")
    ) "WiX compilation"

    Invoke-Native (Join-Path $wixRoot "light.exe") @(
        "-nologo", "-ext", (Join-Path $wixRoot "WixUIExtension.dll"), "-cultures:zh-CN,en-US", "-spdb",
        "-out", (Join-Path $stage $msiName),
        (Join-Path $stage "installer.wixobj")
    ) "MSI linking"

    # --- build the portable ZIP ------------------------------------------
    # portable.flag is created after the MSI so the installed copy never switches to portable
    # mode; only the ZIP carries it.
    New-Item -Type File -Path (Join-Path $payload "portable.flag") -Force | Out-Null
    $zip = Join-Path $stage $zipName
    # Compress-Archive is a cmdlet and has no $LASTEXITCODE, so the archive is verified below.
    Compress-Archive -Path (Join-Path $payload "*") -DestinationPath $zip -Force

    # --- verify the produced packages -------------------------------------
    $msi = Join-Path $stage $msiName
    if (!(Test-Path -LiteralPath $msi)) { throw "The MSI was not produced: $msi" }
    $msiSize = (Get-Item -LiteralPath $msi).Length
    if ($msiSize -le 102400) { throw "The MSI is too small to be valid ($msiSize bytes): $msi" }
    if (!(Test-Path -LiteralPath $zip)) { throw "The portable ZIP was not produced: $zip" }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        $entries = @($archive.Entries | ForEach-Object { $_.FullName -replace '\\', '/' })
    } finally {
        $archive.Dispose()
    }
    foreach ($required in "MPCHC-Scrobbler.exe","portable.flag","ThirdPartyNotices.txt","lang/README.txt") {
        if ($entries -notcontains $required) { throw "The portable ZIP is missing $required. Entries: $($entries -join ', ')" }
    }

    # --- publish ----------------------------------------------------------
    New-Item -Type Directory -Path $out -Force | Out-Null
    # Refresh this version's artifacts so a partial earlier run cannot leave stale files
    # behind. Only the files of this version and architecture are touched.
    foreach ($artifact in $msiName,$zipName,"$name.exe") {
        $stale = Join-Path $out $artifact
        if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Force }
    }
    Copy-Item -LiteralPath $exe -Destination (Join-Path $out "$name.exe") -Force
    foreach ($file in $msiName,$zipName) {
        Copy-Item -LiteralPath (Join-Path $stage $file) -Destination $out -Force
        Write-Output (Join-Path $out $file)
    }
} finally {
    # The cleanup must never replace the error that caused the failure.
    try {
        if (Test-Path -LiteralPath $stage) {
            $stagePath = (Resolve-Path -LiteralPath $stage).Path
            if ((Test-Path -LiteralPath $out) -and ([IO.Path]::GetDirectoryName($stagePath) -eq (Resolve-Path -LiteralPath $out).Path)) {
                Remove-Item -LiteralPath $stagePath -Recurse -Force
            }
        }
    } catch {
        Write-Warning "Could not remove the staging directory $stage : $($_.Exception.Message)"
    }
}

exit 0
