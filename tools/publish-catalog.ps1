# Publish an OPC1 catalog in one step: sign locally, POST the signed blob.
# The adapter private key never leaves this machine. The server accepts a
# catalog whose adapter signature verifies, so no admin session is needed.
param(
    [Parameter(Mandatory)][int]$Version,
    [Parameter(Mandatory)][string[]]$Entry,
    [string]$Pem = (Join-Path $env:USERPROFILE '.oneprint\adapter.pem'),
    [string]$Server = 'https://oneprint.cloud',
    [string]$Openssl = 'C:\Program Files\Git\usr\bin\openssl.exe',
    [switch]$SkipAnchorCheck
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Pem)) { throw "private key not found: $Pem" }
if (-not (Test-Path -LiteralPath $Openssl)) { throw "openssl not found: $Openssl" }

$items = @($Entry | ForEach-Object { $_ -split '[;,]' } | Where-Object { $_ })
foreach ($item in $items) {
    if ($item.Split(':').Count -ne 6) { throw "entry must be vid:pid:driver:mfg:mdl:cmd : $item" }
}

$python = if ($env:PYTHON) { $env:PYTHON } else { 'python' }
$tmp = [IO.Path]::GetTempFileName()
try {
    $signArgs = @((Join-Path $PSScriptRoot 'sign_printer_catalog.py'), '--version', "$Version",
                  '--key', $Pem, '--openssl', $Openssl, '--out', $tmp)
    foreach ($item in $items) { $signArgs += @('--entry', $item) }
    if ($SkipAnchorCheck) { $signArgs += '--skip-anchor-check' }
    & $python @signArgs | Out-Null
    if ($LASTEXITCODE) { throw "signing failed ($LASTEXITCODE)" }

    $wire = -join ([IO.File]::ReadAllBytes($tmp) | ForEach-Object { '{0:x2}' -f $_ })
    $published = Invoke-RestMethod -Uri "$Server/api/v1/control/catalog" -Method Post -TimeoutSec 60 `
        -ContentType 'application/json' -Body (@{ wire = $wire } | ConvertTo-Json)
    Write-Host "published catalog v$Version ($($items.Count) entries, $($wire.Length / 2) bytes, sha256 $($published.sha256))"
} finally {
    Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
}
