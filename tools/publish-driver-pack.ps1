<#
.SYNOPSIS
Compile, sign, and optionally push an OPD1 driver pack to a LAN OnePrint device
or stage it as <sha256>.bin for oneprint.cloud (/catalog/v1/drvpack/<sha256>.bin).
#>
param(
    [Parameter(Mandatory = $true)][string]$Spec,
    [Parameter(Mandatory = $true)][string]$Key,
    [ValidateSet('fleet', 'device')][string]$Scope = 'fleet',
    [string]$OutDir = '',
    [string]$DeviceIp = '',
    [string]$LanToken = '',
    [string]$Python = 'python',
    [switch]$SkipAnchorCheck
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$signer = Join-Path $PSScriptRoot 'sign_driver_pack.py'

$tmpOut = Join-Path ([IO.Path]::GetTempPath()) ('opd1-' + [guid]::NewGuid().ToString('N') + '.bin')
try {
    $argsList = @($signer, '--spec', $Spec, '--key', $Key, '--scope', $Scope, '--out', $tmpOut)
    if ($SkipAnchorCheck) { $argsList += '--skip-anchor-check' }
    & $Python @argsList
    if ($LASTEXITCODE -ne 0) { throw "sign_driver_pack.py failed (exit $LASTEXITCODE)" }

    $bytes = [IO.File]::ReadAllBytes($tmpOut)
    $sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $tmpOut).Hash.ToLowerInvariant()
    $infoJson = & $Python $signer '--inspect' $tmpOut
    $info = $infoJson | ConvertFrom-Json

    if ($OutDir) {
        New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
        $dest = Join-Path $OutDir "$sha.bin"
        Copy-Item -LiteralPath $tmpOut -Destination $dest -Force
        Write-Host "Staged: $dest ($($bytes.Length) bytes)"
        Write-Host "Cloud poll command (fleet):  drvpack $($info.version) $sha $($bytes.Length)"
        Write-Host "Cloud poll command (device): opd <task_uuid> $sha $($bytes.Length)"
    }

    if ($DeviceIp) {
        $uri = "http://$DeviceIp/api/settings/driver-pack?scope=$Scope"
        $headers = @{ 'Content-Type' = 'application/octet-stream' }
        if ($LanToken) { $headers['Authorization'] = "Bearer $LanToken" }
        $resp = Invoke-RestMethod -Method Post -Uri $uri -Headers $headers -Body $bytes
        Write-Host "Pushed to $uri -> $($resp | ConvertTo-Json -Compress)"
    }
} finally {
    if (Test-Path -LiteralPath $tmpOut) { Remove-Item -LiteralPath $tmpOut -Force -ErrorAction SilentlyContinue }
}
