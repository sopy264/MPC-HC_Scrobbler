param(
    [Parameter(Mandatory)][string]$Manifest,
    [Parameter(Mandatory)][string]$TargetPath,
    [Parameter(Mandatory)][string]$Platform,
    [Parameter(Mandatory)][string]$OutputRoot,
    [string]$Version
)

$ErrorActionPreference = "Stop"

$Version = & "$PSScriptRoot/resolve-version.ps1" -Manifest $Manifest -Version $Version
$archMap = @{
    "win32" = "x86"
    "x86"   = "x86"
    "x64"   = "x64"
    "arm64" = "arm64"
}
$arch = $archMap[$Platform.ToLowerInvariant()]
if (!$arch) { throw "Unsupported platform '$Platform'." }

if (!(Test-Path -LiteralPath $TargetPath -PathType Leaf)) {
    throw "Built executable was not found: $TargetPath"
}

$expectedMachine = @{ x86 = 0x014c; x64 = 0x8664; arm64 = 0xaa64 }[$arch]
$reader = [IO.BinaryReader]::new([IO.File]::OpenRead($TargetPath))
try {
    $reader.BaseStream.Position = 0x3c
    $reader.BaseStream.Position = $reader.ReadInt32()
    if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne $expectedMachine) {
        throw "PE machine type mismatch for ${arch}: $TargetPath"
    }
} finally {
    $reader.Dispose()
}

$binaryVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($TargetPath).ProductVersion
if ($binaryVersion -ne $Version) {
    throw "Executable version '$binaryVersion' does not match target version '$Version'."
}

$releaseDir = Join-Path $OutputRoot $Version
$mutex = [Threading.Mutex]::new($false, "Local\MPCHC-Scrobbler-StageRelease")
$acquired = $false
try {
    try {
        $acquired = $mutex.WaitOne([TimeSpan]::FromSeconds(30))
    } catch [Threading.AbandonedMutexException] {
        $acquired = $true
    }
    if (!$acquired) { throw "Timed out waiting for release staging lock." }

    New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null
    $destName = "MPCHC-Scrobbler-$Version-$arch.exe"
    $destPath = Join-Path $releaseDir $destName
    Copy-Item -LiteralPath $TargetPath -Destination $destPath -Force

    $order = @{
        "MPCHC-Scrobbler-$Version-x86.exe"   = 0
        "MPCHC-Scrobbler-$Version-x64.exe"   = 1
        "MPCHC-Scrobbler-$Version-arm64.exe" = 2
    }
    $exes = @(Get-ChildItem -LiteralPath $releaseDir -Filter "MPCHC-Scrobbler-$Version-*.exe" -File |
        Sort-Object { if ($order.ContainsKey($_.Name)) { $order[$_.Name] } else { 99 } }, Name)

    $lines = foreach ($file in $exes) {
        $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash  $($file.Name)"
    }
    $sumsPath = Join-Path $releaseDir "SHA256SUMS.txt"
    $content = ($lines -join "`n") + "`n"
    [IO.File]::WriteAllText($sumsPath, $content, [Text.UTF8Encoding]::new($false))
} finally {
    if ($acquired) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}

Write-Host "Staged release binary: $destPath"
Write-Host "Updated checksums:     $sumsPath"
