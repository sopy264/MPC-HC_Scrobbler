# Run from PowerShell. Builds cue-test.exe against vcpkg's static libcue and runs it.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CuePath,
    [ValidateSet('x64', 'x86', 'arm64')]
    [string]$Architecture = 'x64'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$cue = (Resolve-Path -LiteralPath $CuePath).ProviderPath
$triplet = "$Architecture-windows-static"
$vcpkgPrefix = Join-Path $root "vcpkg_installed\$triplet\$triplet"
$cueInclude = Join-Path $vcpkgPrefix 'include'
$cueLib = Join-Path $vcpkgPrefix 'lib\cue.lib'
if (-not (Test-Path -LiteralPath $cueLib -PathType Leaf)) {
    throw "Static libcue library not found at $cueLib. Build the solution once so vcpkg installs libcue."
}

$component = if ($Architecture -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' }
             else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Could not find the Visual Studio Installer or its vswhere.exe.'
}
$devCmd = & $vswhere -latest -products '*' -requires $component -find 'Common7\Tools\VsDevCmd.bat' |
    Select-Object -First 1
if ($LASTEXITCODE -ne 0 -or -not $devCmd) {
    throw "Could not find Visual Studio C++ build tools for $Architecture."
}

$output = Join-Path (Join-Path $root 'artifacts/cue-test') $Architecture
New-Item -ItemType Directory -Force -Path $output | Out-Null

$build = [Diagnostics.ProcessStartInfo]::new()
$build.FileName = $env:ComSpec
$build.Arguments = '/d /c call "%CUE_TEST_DEV_CMD%" -no_logo -arch=' + $Architecture +
    ' && cl.exe /nologo /W3 /std:c17 /utf-8 /MT /I"%CUE_TEST_INCLUDE%" /Fe:cue-test.exe "%CUE_TEST_PROBE_SOURCE%" "%CUE_TEST_PARSER_SOURCE%" "%CUE_TEST_LIB%"'
$build.WorkingDirectory = $output
$build.UseShellExecute = $false
$build.EnvironmentVariables['CUE_TEST_DEV_CMD'] = $devCmd
$build.EnvironmentVariables['CUE_TEST_INCLUDE'] = $cueInclude
$build.EnvironmentVariables['CUE_TEST_LIB'] = $cueLib
$build.EnvironmentVariables['CUE_TEST_PROBE_SOURCE'] = Join-Path $PSScriptRoot 'cue-test.c'
$build.EnvironmentVariables['CUE_TEST_PARSER_SOURCE'] = Join-Path $root 'cue_sheet.c'
$process = [Diagnostics.Process]::Start($build)
try {
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        throw "Compilation for $Architecture failed with exit code $($process.ExitCode)."
    }
} finally {
    $process.Dispose()
}

$probe = Join-Path $output 'cue-test.exe'
& $probe $cue
if ($LASTEXITCODE -ne 0) { throw "CUE probe failed with exit code $LASTEXITCODE." }
