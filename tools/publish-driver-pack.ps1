<#
.SYNOPSIS
Compile, sign, and optionally push an OPD1 driver pack to a LAN OnePrint device
or stage it as <sha256>.bin for oneprint.cloud (/catalog/v1/drvpack/<sha256>.bin).
#>
param(
    [Parameter(Mandatory = $true)][string]$Spec,
    [string]$Key = (Join-Path $env:USERPROFILE '.oneprint\adapter.pem'),
    [ValidateSet('fleet', 'device')][string]$Scope = 'fleet',
    [string]$OutDir = '',
    [string]$DeviceIp = '',
    [string]$DeviceId = '',
    [string]$LanToken = '',
    [switch]$Publish,
    [string]$Server = 'https://oneprint.cloud',
    [string]$Python = '',
    [string]$Openssl = '',
    [switch]$SkipAnchorCheck
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$signer = Join-Path $PSScriptRoot 'sign_driver_pack.py'

if (-not (Test-Path -LiteralPath $Key)) { throw "private key not found: $Key" }
$opensslCandidates = @(
    $Openssl,
    (Get-Command openssl -ErrorAction SilentlyContinue).Source,
    'C:\Program Files\Git\usr\bin\openssl.exe',
    'D:\Program Files\Git\usr\bin\openssl.exe'
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$resolvedOpenssl = $opensslCandidates | Select-Object -First 1
if (-not $resolvedOpenssl) { throw "openssl not found; pass -Openssl <path>" }

$pythonCandidates = @(
    $Python,
    $env:PYTHON,
    $env:IDF_PYTHON,
    (Join-Path $env:LOCALAPPDATA 'Python\pythoncore-3.12-64\python.exe'),
    (Get-Command python -ErrorAction SilentlyContinue).Source
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$resolvedPython = $pythonCandidates | Select-Object -First 1
if (-not $resolvedPython) { throw "python not found; pass -Python <path>" }

$tmpOut = Join-Path ([IO.Path]::GetTempPath()) ('opd1-' + [guid]::NewGuid().ToString('N') + '.bin')
try {
    $argsList = @($signer, '--spec', $Spec, '--key', $Key, '--openssl', $resolvedOpenssl, '--scope', $Scope, '--out', $tmpOut)
    if ($SkipAnchorCheck) { $argsList += '--skip-anchor-check' }
    & $resolvedPython @argsList
    if ($LASTEXITCODE -ne 0) { throw "sign_driver_pack.py failed (exit $LASTEXITCODE)" }

    $bytes = [IO.File]::ReadAllBytes($tmpOut)
    $sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $tmpOut).Hash.ToLowerInvariant()
    $infoJson = & $resolvedPython $signer '--inspect' $tmpOut
    $info = $infoJson | ConvertFrom-Json

    if ($OutDir) {
        New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
        $dest = Join-Path $OutDir "$sha.bin"
        Copy-Item -LiteralPath $tmpOut -Destination $dest -Force
        Write-Host "Staged: $dest ($($bytes.Length) bytes)"
        Write-Host "Cloud poll command (fleet):  drvpack $($info.version) $sha $($bytes.Length)"
        Write-Host "Cloud poll command (device): opd <task_uuid> $sha $($bytes.Length)"
    }

    if ($Publish) {
        $wire = -join ($bytes | ForEach-Object { '{0:x2}' -f $_ })
        $publishBody = @{ scope = $Scope; wire = $wire }
        if ($Scope -eq 'device') {
            if (-not $DeviceId) { throw "-DeviceId is required when -Scope device is used" }
            $publishBody.device = $DeviceId
        }
        $published = Invoke-RestMethod -Uri "$Server/api/v1/control/drvpack" -Method Post -TimeoutSec 60 `
            -ContentType 'application/json' -Body ($publishBody | ConvertTo-Json)
        Write-Host "Published OPD1 ($Scope) v$($published.version) ($($bytes.Length) bytes, sha256 $($published.sha256))"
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
