param([Parameter(Mandatory)][string]$Manifest, [string]$Version)
if (!$Version) {
    $Version = (Get-Content -Raw -LiteralPath $Manifest | ConvertFrom-Json).'version-string'
}
if ($Version -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') {
    throw "Expected a three-part application version, got '$Version'."
}
$parts = $Version.Split('.')
if ([decimal]$parts[0] -gt 65535 -or [decimal]$parts[1] -gt 65535 -or [decimal]$parts[2] -gt 65535) {
    throw "Version $Version exceeds Windows version resource limits."
}
return $Version
