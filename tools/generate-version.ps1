param(
    [Parameter(Mandatory)][string]$Manifest,
    [Parameter(Mandatory)][string]$Header,
    [string]$Version
)
$ErrorActionPreference = "Stop"
$Version = & "$PSScriptRoot/resolve-version.ps1" -Manifest $Manifest -Version $Version
$parts = $Version.Split('.')
$directory = Split-Path -Parent $Header
[IO.Directory]::CreateDirectory($directory) | Out-Null
$defines = "#define APP_VERSION_TEXT `"$Version`"`r`n#define APP_VERSION_NUMBERS $($parts -join ','),0`r`n"
[IO.File]::WriteAllText($Header, $defines)
$template = [IO.File]::ReadAllText((Join-Path (Split-Path -Parent $Manifest) 'app.manifest'))
[IO.File]::WriteAllText((Join-Path $directory 'versioned.manifest'), $template.Replace('@APP_VERSION@', "$Version.0"))
