# Sign, locally verify and (only with -Upload) upload one firmware image.
# The local verify step is mandatory: a package that does not match
# src/ota_public_key.inc is never sent to a device.
param(
    [Parameter(Mandatory)][string]$Image,
    [Parameter(Mandatory)][string]$Out,
    [string]$Python = '',
    [string]$Target = '',
    [switch]$Upload
)
$ErrorActionPreference = 'Stop'
if (-not $Target) { $Target = if ($env:ONEPRINT_DEVICE_HOST) { $env:ONEPRINT_DEVICE_HOST } else { 'oneprint.local' } }
if (-not $Python) {
    if ($env:IDF_PYTHON_ENV_PATH) { $Python = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe' }
    else { $Python = 'python' }
}
$sign = Join-Path $PSScriptRoot 'sign_ota.ps1'
$verify = Join-Path $PSScriptRoot 'verify_ota.py'
$pub = Join-Path $PSScriptRoot '..\src\ota_public_key.inc'
& $sign -Image $Image -Out $Out
if (-not (Test-Path -LiteralPath $Out)) { throw 'signing did not produce the package' }
& $Python $verify $Out $pub
if ($LASTEXITCODE -ne 0) { throw 'local OTA verification failed; not uploading' }
if ($Upload) {
    & $Python (Join-Path $PSScriptRoot 'signed_ota.py') $Target $Out
    if ($LASTEXITCODE -ne 0) { throw 'OTA upload failed or was not confirmed' }
}
Write-Output "OTA package ready: $Out"
