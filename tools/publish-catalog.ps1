# Publish an OPC1 catalog in one step: sign locally, POST the signed blob.
# The adapter private key never leaves this machine. The server accepts a
# catalog whose adapter signature verifies, so no admin session is needed.
param(
    [Parameter(Mandatory)][int]$Version,
    [string[]]$Entry = @(),
    [switch]$FromServer,
    [string]$Pem = (Join-Path $env:USERPROFILE '.oneprint\adapter.pem'),
    [string]$Server = 'https://oneprint.cloud',
    [string]$CatalogToken = $env:CONTROL_CATALOG_TOKEN,
    [string]$Openssl = '',
    [switch]$SkipAnchorCheck
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Pem)) { throw "private key not found: $Pem" }
$opensslCandidates = @(
    $Openssl,
    (Get-Command openssl -ErrorAction SilentlyContinue).Source,
    'C:\Program Files\Git\usr\bin\openssl.exe',
    'D:\Program Files\Git\usr\bin\openssl.exe'
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$Openssl = $opensslCandidates | Select-Object -First 1
if (-not $Openssl) { throw "openssl not found; pass -Openssl <path>" }

$pythonCandidates = @(
    $env:PYTHON,
    $env:IDF_PYTHON,
    (Join-Path $env:LOCALAPPDATA 'Python\pythoncore-3.12-64\python.exe'),
    (Get-Command python -ErrorAction SilentlyContinue).Source
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$python = $pythonCandidates | Select-Object -First 1
if (-not $python) { throw "python not found; set PYTHON or IDF_PYTHON" }

$catalogHeaders = @{}
if ($CatalogToken) { $catalogHeaders['Authorization'] = "Bearer $CatalogToken" }

if ($FromServer) {
    $Entry = @((Invoke-RestMethod -Uri "$Server/api/v1/control/catalog/rules" -Headers $catalogHeaders -TimeoutSec 30).rules | ForEach-Object {
        '{0}:{1}:{2}:{3}:{4}:{5}' -f $_.vid.ToString('x4'), $_.pid.ToString('x4'), $_.driver, $_.mfg, $_.mdl, $_.cmd })
}
$items = @($Entry | ForEach-Object { $_ -split ';' } | Where-Object { $_ })
if (-not $items.Count) { throw 'no rules: add them in the admin or pass -Entry' }
foreach ($item in $items) {
    if ($item.Split(':').Count -ne 6) { throw "entry must be vid:pid:driver:mfg:mdl:cmd : $item" }
}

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
