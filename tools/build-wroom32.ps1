# Build OnePrint for ESP32-WROOM-32 (4 MB Flash, 0 PSRAM, pure network print gateway).
[CmdletBinding()]
param([string]$Version, [string]$OtaHost, [switch]$PthreadDiag, [switch]$HeapDiag, [switch]$Reconfigure)
if ($Version -match '["\\]') { throw 'Version must not contain quotes or backslashes.' }
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
if (-not $env:IDF_PATH) {
    $localEnv = Join-Path (Split-Path -Parent $project) 'source-build-env.ps1'
    if (-not (Test-Path -LiteralPath $localEnv)) { throw 'Activate an ESP-IDF environment first.' }
    . $localEnv
}
$env:IDF_TARGET = 'esp32'
Push-Location -LiteralPath $project
$cmake = Join-Path $project 'CMakeLists.txt'
$cmakeOriginal = $null
try {
    if ($Version) {
        $cmakeOriginal = [IO.File]::ReadAllBytes($cmake)
        $bom = $cmakeOriginal.Length -ge 3 -and $cmakeOriginal[0] -eq 0xEF -and
               $cmakeOriginal[1] -eq 0xBB -and $cmakeOriginal[2] -eq 0xBF
        $offset = if ($bom) { 3 } else { 0 }
        $text = [Text.Encoding]::UTF8.GetString($cmakeOriginal, $offset, $cmakeOriginal.Length - $offset)
        $updated = [regex]::Replace($text, '(?m)^set\(PROJECT_VER\s+"[^"]*"\)',
                                    "set(PROJECT_VER `"$Version`")")
        if ($updated -eq $text) { throw "PROJECT_VER not found in $cmake" }
        $bytes = [Text.Encoding]::UTF8.GetBytes($updated)
        if ($bom) { $bytes = [byte[]](0xEF, 0xBB, 0xBF) + $bytes }
        [IO.File]::WriteAllBytes($cmake, $bytes)
    }
    python tools/gen_local_config.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    python tools/gen_web.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }

    $build = 'build-wroom32'
    if ($Reconfigure -and (Test-Path -LiteralPath $build)) {
        Remove-Item -Recurse -Force -LiteralPath (Join-Path $build 'sdkconfig') -ErrorAction SilentlyContinue
    }
    [string[]]$extra = @(
        '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults.wroom32',
        '-DPRINTSERVER_USBIP=OFF',
        '-DPRINTSERVER_USBIP_IMPORT=OFF',
        '-DPRINTSERVER_EMBED_HP1020_FW='
    )
    if ($OtaHost) { $extra += "-DOTA_HOST=$OtaHost" }
    if ($PthreadDiag) { $extra += '-DPRINTSERVER_PTHREAD_DIAG=ON' }
    else { $extra += '-DPRINTSERVER_PTHREAD_DIAG=OFF' }
    if ($HeapDiag) { $extra += '-DPRINTSERVER_HEAP_DIAG=ON' }
    else { $extra += '-DPRINTSERVER_HEAP_DIAG=OFF' }

    python (Join-Path $env:IDF_PATH 'tools/idf.py') -B $build -DIDF_TARGET=esp32 -DCOMPONENTS=src "-DSDKCONFIG=$project/$build/sdkconfig" @extra build
    exit $LASTEXITCODE
} finally {
    if ($null -ne $cmakeOriginal) { [IO.File]::WriteAllBytes($cmake, $cmakeOriginal) }
    Pop-Location
}
