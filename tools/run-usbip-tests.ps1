# Build and run the two USB/IP host tests with gcc; no hardware required.
param([string]$CC = 'gcc')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hostDir = Join-Path $root 'host'
Push-Location -LiteralPath $hostDir
try {
    $common = @('-O1','-g','-Wall','-Wextra','-Wno-unused-parameter','-ffp-contract=off','-I.','-I../src')
    & $CC @common '-Wno-unused-function' '-Wno-unused-variable' `
        'usbip_session_host.c' '../src/usbip_wire.c' '-o' 'usbip_session_host.exe'
    if ($LASTEXITCODE) { throw 'usbip_session_host build failed' }
    & $CC @common 'usbip_wire_host.c' '../src/usbip_wire.c' '-o' 'usbip_wire_host.exe'
    if ($LASTEXITCODE) { throw 'usbip_wire_host build failed' }
    & (Join-Path $hostDir 'usbip_wire_host.exe')
    if ($LASTEXITCODE) { throw 'usbip_wire_host test failed' }
    & (Join-Path $hostDir 'usbip_session_host.exe')
    if ($LASTEXITCODE) { throw 'usbip_session_host test failed' }
    Write-Output 'USB/IP host tests passed (no hardware)'
} finally {
    Pop-Location
}
